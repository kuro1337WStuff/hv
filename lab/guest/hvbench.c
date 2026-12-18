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
 * Usage: hvbench.exe [--quick] [--no-profile] [--target-ms N] [--batches N] [--only NAME] [log-path]
 *   --quick       5 ms batches, 3 batches, 100 ms idle window (smoke test)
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
 * requests around every workload, then the DUMP request that makes the
 * hypervisor print its HV:XPROF table with MARK=HVBENCH_MARK_END; exit
 * count (slot 32); retire. The retire is sent only after the log file,
 * HVBENCH_END line included, has been flushed to disk, so it is the last
 * thing a run does that a serial watcher can see. The run is complete on
 * the serial side when
 *   profile=on : the HV:XPROF:END line of the dump with that mark is out,
 *                then an accepted exit count and the accepted retire;
 *   otherwise  : the second exit count was accepted with sequence 2
 *                (RCX=8000002000000000) and the retire after it. That
 *                fixed RCX holds for --no-profile with an undisturbed
 *                session; after a re-establish or an accepted-but-refused
 *                probe the sequence differs, a watcher times out, and the
 *                result checker decides from the count values instead.
 * A watcher that stops at the first establish/count/retire receipt of
 * another client (hvwire at logon) stops before this program has run.
 *
 * Output (space-separated key=value; one line each):
 *   HVBENCH_RUN   arm, profile state, clocks, CPUID vendor strings, options
 *   HVBENCH       one per workload: units, qpc_ticks, qpc_hz, qpc_ns,
 *                 tsc_cycles, per-unit p50/min/max over the batches, and
 *                 check = sum of the batches' check values (see each
 *                 workload; 0 for the failure/backward-step counters)
 *   HVBENCH_XPROF one per profile window (arm=hv only): window totals.
 *                 fast_count / fast_cycles are the exits the hypervisor's
 *                 entry stub retired without reaching its run loop (zero
 *                 where it retires none): they are in no HVBENCH_XEXIT row
 *                 and not in total_exits; tiling=ok means host + guest +
 *                 serial + fast cycles equal tsc_elapsed
 *   HVBENCH_XEXIT one per EXITCODE with exits in that window
 *   HVBENCH_END   result
 *
 * Method. Each workload is first run with a doubling unit count until one
 * batch takes target-ms (or the workload's cap); that count is then timed
 * for `batches` batches. Calibration and all printing are outside the
 * profile window; the window holds the timed batches plus, per batch, two
 * QPC and two RDTSC reads and the workload's prepare/cleanup
 * (VirtualAlloc/VirtualFree for mem_first_touch_4k). A window during which
 * the wire session had to be re-established (another client used the
 * hypervisor's single session) is reported as status=session_replaced and
 * fails the run. Under the lab hypervisor RDTSC is intercepted, so
 * the guest's TSC is a synthesized clock and the timer rows measure exits. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <io.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/stock_exit_profile_wire.h"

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

UINT64 hvb_wire(UINT64 rcx_packed, UINT64 rdx_operand, UINT64 r8_operand, UINT64 r11_tag, UINT64 *out_r10);
UINT64 hvb_cpuid_loop(UINT32 leaf, UINT64 count);
UINT64 hvb_rdtsc_lfence_loop(UINT64 count);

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

static FILE *g_log;
static UINT32 g_seq;
static UINT64 g_requests, g_qpc_hz;
static int g_wire = WIRE_NOHV, g_fail;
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
    UINT64 r10 = 0;
    *rax = hvb_wire(packed, rdx, r8, HVBENCH_TAG, &r10);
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

/* StockXprofCall transport for slot 33. */
static int wire_call(void *context, UINT64 subop, UINT64 rdx, UINT64 r8, UINT64 *rax)
{
    (void)context;
    return wire_op(HV_WIRE_SLOT_EXIT_PROFILE, subop, rdx, r8, rax, 1);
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
static UINT64 work_rdtsc(UINT64 units) { return hvb_rdtsc_lfence_loop(units); }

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

/* check = samples lower than their predecessor */
static __declspec(noinline) UINT64 work_qpc(UINT64 units)
{
    LARGE_INTEGER now;
    LONGLONG previous = 0;
    UINT64 backward = 0;
    while (units--) {
        QueryPerformanceCounter(&now);
        backward += now.QuadPart < previous;
        previous = now.QuadPart;
    }
    return backward;
}

static UINT64 work_sleep(UINT64 ms) { Sleep((DWORD)ms); return 0; }

typedef struct {
    const char *name, *unit;
    int ratio;              /* 1: comparable between the two arms */
    UINT64 (*run)(UINT64);
    int (*prepare)(UINT64);
    void (*cleanup)(void);
    UINT64 min_units, max_units; /* equal: fixed work, one batch */
} Workload;

/* Names follow the rows of the benchmark figures where the work matches. */
static Workload workloads[] = {
    { "compute_splitmix",         "iteration", 1, work_splitmix, 0, 0, 1u << 16, 1ull << 34 },
    { "cpuid_leaf0",              "op",        1, work_cpuid0, 0, 0, 16, 1u << 24 },
    { "cpuid_leaf1",              "op",        1, work_cpuid1, 0, 0, 16, 1u << 24 },
    { "mem_first_touch_4k",       "page",      1, work_touch, prepare_mem, cleanup_mem, 256, 16384 },
    { "syscall_nt_query_process", "op",        1, work_syscall, prepare_syscall, 0, 64, 1u << 26 },
    { "qpc_read",                 "op",        1, work_qpc, 0, 0, 64, 1u << 28 },
    { "rdtsc_lfence",             "op",        1, work_rdtsc, 0, 0, 64, 1u << 28 },
    { "idle_sleep",               "ms",        0, work_sleep, 0, 0, 1000, 1000 },
};

typedef struct { UINT64 qpc, tsc, check; } Batch;

static int run_batch(const Workload *w, UINT64 units, Batch *batch)
{
    LARGE_INTEGER q0, q1;
    UINT64 t0, t1;
    if (w->prepare && !w->prepare(units)) return 0;
    QueryPerformanceCounter(&q0);
    t0 = __rdtsc();
    batch->check = w->run(units);
    t1 = __rdtsc();
    QueryPerformanceCounter(&q1);
    if (w->cleanup) w->cleanup();
    batch->qpc = (UINT64)(q1.QuadPart - q0.QuadPart);
    batch->tsc = t1 - t0;
    return 1;
}

static double qpc_ns(UINT64 ticks) { return (double)ticks * 1e9 / (double)g_qpc_hz; }

static int compare_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

/* The one window buffer (fixed memory). */
static StockXprofRow g_rows[MAX_ROWS];
static UINT64 g_meta[STOCK_XPROF_META_COUNT];
static UINT32 g_row_count;
enum { WINDOW_SESSION_REPLACED = StockXprofClientNoMark + 1 };

/* Latch (total or delta) and read one profile window into the buffer.
 * @since: g_reestablished when the window opened (after its accepted MARK
 * for a delta). If the read succeeded but the session had to be
 * re-established since then, another client was active on the single
 * session: the window may hold its exits or its latch, and is reported as
 * session_replaced instead of ok. */
static int read_window(int delta, UINT64 since)
{
    int status = stock_xprof_client_read(wire_call, 0, delta, g_rows, MAX_ROWS, &g_row_count, g_meta);
    return status == StockXprofClientOk && g_reestablished != since ? WINDOW_SESSION_REPLACED : status;
}

/* Print the window read by read_window(), whose result is @status. */
static void print_window(const char *name, int delta, int status)
{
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
     * zero where it retires nothing. */
    {
        int sum_ok = meta[STOCK_XPROF_META_SUM_COUNTS] == meta[STOCK_XPROF_META_TOTAL_EXITS];
        int tile_ok = meta[STOCK_XPROF_META_HOST_CYCLES] + meta[STOCK_XPROF_META_GUEST_CYCLES] +
                      meta[STOCK_XPROF_META_SERIAL_CYCLES] + meta[STOCK_XPROF_META_FAST_CYCLES] ==
                      meta[STOCK_XPROF_META_TSC_ELAPSED];
        if (!sum_ok) g_fail = 1;
        emit("HVBENCH_XPROF v=1 workload=%s window=%s status=ok rows=%u total_exits=%llu sum_counts=%llu sum=%s "
             "ovf_count=%llu ovf_cycles=%llu ovf_last=0x%llx host_cycles=%llu guest_cycles=%llu serial_cycles=%llu "
             "fast_count=%llu fast_cycles=%llu tsc_elapsed=%llu tiling=%s ref_100ns=%llu tsc_backward=%llu\n",
             name, delta ? "delta" : "total", count, meta[STOCK_XPROF_META_TOTAL_EXITS],
             meta[STOCK_XPROF_META_SUM_COUNTS], sum_ok ? "ok" : "MISMATCH", meta[STOCK_XPROF_META_OVF_COUNT],
             meta[STOCK_XPROF_META_OVF_CYCLES], meta[STOCK_XPROF_META_OVF_LAST], meta[STOCK_XPROF_META_HOST_CYCLES],
             meta[STOCK_XPROF_META_GUEST_CYCLES], meta[STOCK_XPROF_META_SERIAL_CYCLES],
             meta[STOCK_XPROF_META_FAST_COUNT], meta[STOCK_XPROF_META_FAST_CYCLES],
             meta[STOCK_XPROF_META_TSC_ELAPSED], tile_ok ? "ok" : "gap", meta[STOCK_XPROF_META_REF_ELAPSED],
             meta[STOCK_XPROF_META_TSC_BACKWARD]);
    }
    for (i = 0; i < count; ++i)
        emit("HVBENCH_XEXIT v=1 workload=%s window=%s exitcode=0x%llx count=%llu cycles=%llu\n", name,
             delta ? "delta" : "total", rows[i].key, rows[i].count, rows[i].cycles);
}

static int measure(const Workload *w, unsigned index, UINT64 target_ms, unsigned batches)
{
    Batch batch[MAX_BATCHES];
    double ns[MAX_BATCHES], cycles[MAX_BATCHES];
    UINT64 units = w->min_units, qpc = 0, tsc = 0, check = 0, rax = 0, since;
    unsigned i, capped = 0;
    int marked = 0, window = StockXprofClientRejected;

    if (w->min_units == w->max_units) batches = 1;
    else for (;;) { /* calibration, outside the profile window */
        if (!run_batch(w, units, &batch[0])) goto skipped;
        if (qpc_ns(batch[0].qpc) >= (double)target_ms * 1e6) break;
        if (units >= w->max_units) { capped = 1; break; }
        units = units * 2 > w->max_units ? w->max_units : units * 2;
    }
    if (g_profile)
        marked = wire_call(0, STOCK_XPROF_OP_MARK, STOCK_XPROF_LAYOUT, 0, &rax) &&
                 rax >> 32 == ((STOCK_XPROF_TAG << 8) | STOCK_XPROF_ST_OK);
    since = g_reestablished;
    for (i = 0; i < batches; ++i) {
        if (!run_batch(w, units, &batch[i])) goto skipped;
        qpc += batch[i].qpc; tsc += batch[i].tsc; check += batch[i].check;
        ns[i] = qpc_ns(batch[i].qpc) / (double)units;
        cycles[i] = (double)batch[i].tsc / (double)units;
    }
    /* close the window before anything is printed: console and file output are not the workload */
    if (marked) window = read_window(1, since);
    qsort(ns, batches, sizeof ns[0], compare_double);
    qsort(cycles, batches, sizeof cycles[0], compare_double);
    emit("HVBENCH v=1 workload=%s index=%u unit=%s ratio=%d batches=%u batch_units=%llu units=%llu capped=%u "
         "qpc_ticks=%llu qpc_hz=%llu qpc_ns=%.0f tsc_cycles=%llu "
         "ns_per_unit_p50=%.3f ns_per_unit_min=%.3f ns_per_unit_max=%.3f "
         "tsc_per_unit_p50=%.3f tsc_per_unit_min=%.3f tsc_per_unit_max=%.3f check=0x%llx\n",
         w->name, index, w->unit, w->ratio, batches, units, units * batches, capped, qpc, g_qpc_hz, qpc_ns(qpc), tsc,
         ns[batches / 2], ns[0], ns[batches - 1], cycles[batches / 2], cycles[0], cycles[batches - 1], check);
    if (g_profile) {
        if (marked) print_window(w->name, 1, window);
        else { emit("HVBENCH_XPROF v=1 workload=%s window=delta status=mark_failed rows=0\n", w->name); g_fail = 1; }
        /* serial receipt of the guest's own numbers: M = index:8 | units:56, V = QPC ticks */
        wire_call(0, STOCK_XPROF_OP_NOTE, ((UINT64)index << 56) | ((units * batches) & ((1ull << 56) - 1)),
                  qpc, &rax);
    }
    return 1;
skipped:
    emit("HVBENCH v=1 workload=%s index=%u unit=%s status=skipped\n", w->name, index, w->unit);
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

int main(int argc, char **argv)
{
    const char *only = NULL, *log_path = NULL, *profile = "off";
    UINT64 target_ms = 40, rax = 0, tsc0, tsc1, idle_ms = 1000, exits_start = 0, exits_end = 0;
    unsigned batches = 7, done = 0, i;
    int want_profile = 1, counted = 0;
    char vendor[13], hv_vendor[13] = "";
    int r[4], a;
    LARGE_INTEGER hz, q0, q1;
    SYSTEM_INFO system;

    for (a = 1; a < argc; ++a) {
        if (!strcmp(argv[a], "--quick")) { target_ms = 5; batches = 3; idle_ms = 100; }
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
        if (workloads[i].run == work_sleep) workloads[i].min_units = workloads[i].max_units = idle_ms;

    QueryPerformanceFrequency(&hz);
    g_qpc_hz = (UINT64)hz.QuadPart;
    cpuid_text(0, vendor);
    __cpuid(r, 1);
    if ((unsigned)r[2] >> 31) cpuid_text(0x40000000u, hv_vendor);
    GetSystemInfo(&system);
    g_wire = wire_establish();
    if (g_wire == WIRE_OK) {
        /* the hypervisor's own exit counter (slot 32), present with or without the profile */
        counted = wire_op(HV_WIRE_SLOT_DIAG, 0, 0, 0, &exits_start, 1);
        if (want_profile) {
            /* probe without retry: a refusal must not disturb the sequence the end marker relies on */
            g_profile = wire_op(HV_WIRE_SLOT_EXIT_PROFILE, STOCK_XPROF_OP_MARK, STOCK_XPROF_LAYOUT, 0, &rax, 0) &&
                        rax >> 32 == ((STOCK_XPROF_TAG << 8) | STOCK_XPROF_ST_OK);
            profile = g_profile ? "on" : "unavailable";
        }
    }
    emit("HVBENCH_RUN v=1 arm=%s wire=%s profile=%s qpc_hz=%llu target_ms=%llu batches=%u cpus=%lu uptime_ms=%llu "
         "cpu_vendor=%s cpuid1_eax=0x%08x hv_vendor=%s hv_exits_start=%llu\n",
         g_wire == WIRE_OK ? "hv" : "nohv", wire_names[g_wire], profile, g_qpc_hz, target_ms, batches,
         system.dwNumberOfProcessors, (UINT64)GetTickCount64(), vendor, (unsigned)r[0],
         hv_vendor[0] ? hv_vendor : "none", exits_start);
    if (g_wire == WIRE_REJECTED || (g_wire == WIRE_OK && !counted)) g_fail = 1; /* answered, then refused */
    if (g_profile) print_window("__at_start__", 0, read_window(0, g_reestablished));

    QueryPerformanceCounter(&q0);
    tsc0 = __rdtsc();
    for (i = 0; i < sizeof workloads / sizeof workloads[0]; ++i)
        if (!only || !strcmp(only, workloads[i].name)) done += (unsigned)measure(&workloads[i], i, target_ms, batches);
    tsc1 = __rdtsc();
    QueryPerformanceCounter(&q1);

    if (g_profile) {
        UINT64 before = g_requests;
        Batch read_cost;
        LARGE_INTEGER r0, r1;
        QueryPerformanceCounter(&r0);
        read_cost.tsc = __rdtsc();
        print_window("__at_end__", 0, read_window(0, g_reestablished));
        read_cost.tsc = __rdtsc() - read_cost.tsc;
        QueryPerformanceCounter(&r1);
        read_cost.qpc = (UINT64)(r1.QuadPart - r0.QuadPart);
        /* not a workload ratio: includes printing, and the hypervisor writes one serial receipt per request */
        emit("HVBENCH v=1 workload=wire_xprof_read index=%u unit=request ratio=0 batches=1 batch_units=%llu units=%llu "
             "capped=0 qpc_ticks=%llu qpc_hz=%llu qpc_ns=%.0f tsc_cycles=%llu\n",
             (unsigned)(sizeof workloads / sizeof workloads[0]), g_requests - before, g_requests - before,
             read_cost.qpc, g_qpc_hz, qpc_ns(read_cost.qpc), read_cost.tsc);
        if (!wire_call(0, STOCK_XPROF_OP_DUMP, HVBENCH_MARK_END, 0, &rax)) g_fail = 1;
    }
    if (g_wire == WIRE_OK && !wire_op(HV_WIRE_SLOT_DIAG, 0, 0, 0, &exits_end, 1)) g_fail = 1;
    if (!done) g_fail = 1;
    /* wire_requests counts the retire that follows this line */
    emit("HVBENCH_END v=1 result=%s arm=%s profile=%s workloads=%u wire_requests=%llu hv_exits_end=%llu "
         "run_qpc_ns=%.0f run_tsc_cycles=%llu tsc_hz_est=%.0f\n",
         g_fail ? "FAIL" : "PASS", g_wire == WIRE_OK ? "hv" : "nohv", profile, done,
         g_requests + (g_wire == WIRE_OK ? 1u : 0u), exits_end,
         qpc_ns((UINT64)(q1.QuadPart - q0.QuadPart)), tsc1 - tsc0,
         q1.QuadPart > q0.QuadPart ? (double)(tsc1 - tsc0) * (double)g_qpc_hz / (double)(q1.QuadPart - q0.QuadPart) : 0.0);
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
