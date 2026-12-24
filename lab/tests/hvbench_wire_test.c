/* Host end-to-end test of the guest benchmark's hypervisor arm: the real
 * lab/guest/hvbench.c is compiled into this program and the four assembly
 * entry points of hvbench.asm are replaced, under other names, by a simulated
 * guest/hypervisor boundary (hvbench_state.asm is linked as it is) that
 * drives the real wire dispatcher and the real exit-profile hooks (host
 * TSC). No VM, SVM or privileged instruction; CPUID and RDTSC "exits" are
 * simulated calls. Also covers the no-hypervisor arm and a session that
 * another client replaces mid-run. The rows that call Windows (timers,
 * threads, files, a child process, 256 MiB of memory) do so for real on
 * this workstation: the file rows write hvbench-file.tmp beside this
 * program and process_spawn starts this program with --spawn-child.
 * Clocks: the hypervisor's reference clock (run->last_clock, sampled at
 * each simulated #VMEXIT) is this workstation's QPC in 100 ns units; the
 * guest's QPC and TSC are this workstation's QPC and TSC, through
 * sim_qpc()/sim_rdtsc() so that a case can step them back, stop them, slow
 * them down or skew them for one thread.
 * Processors: the program sees a machine of sim_cpus processors, 1 or 2. The
 * process is bound to two of this workstation's for the whole test; the
 * simulated board has one vCPU per processor the program sees, and an exit is
 * booked on the vCPU of the processor it happened on.
 * The two carriers of a request (CPUID, VMMCALL) are tested on the real
 * request routines of hvbench.asm and hvwire.asm, linked here, with the real
 * lab/guest/hvwire.c compiled in too (carrier_cases()). An exception handler
 * plays whoever is below: accepted, rejected, consumed with RAX changed and R10
 * as sent, or nobody (#UD). Both instructions are replaced by UD2 while they
 * are played; the benchmark run without a hypervisor executes the real VMMCALL.
 * hvbench_wire_regs.asm holds the registers around a call. */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_hypercall.h" /* identical HV_WIRE_* redefinitions in hvbench.c must compile */
#include "../../firmware/stock_exit_cpuid.h" /* the lab hypervisor's CPUID policy */
static void sim_cpuid(int regs[4], unsigned leaf);
#define HVB_CPUID(regs, leaf) sim_cpuid((regs), (leaf)) /* the simulated guest's CPUID feature bits */
/* Exercise resource failures without requiring a large-page privilege or a
 * particular CPU layout. Keep the real OS events, page protections and thread. */
static UINT64 protects, protects_readonly, flushes, decommits_written, cpuid_loops, rdtsc_loops;
static DWORD_PTR main_mask; /* the latest mask the test's thread gave itself */
static HANDLE failed_peer;
static int refuse_affinity, limit_large;
static int hold_helper; /* the next thread bound by another one stays suspended; failed_peer is its handle */
static DWORD helper_test_thread;   /* the thread that runs the unit tests (and the benchmark) */
/* No case depends on how fast another thread gets a processor. What a thread has to do is waited for up to
 * ALIVE_MS, which only a dead one reaches. Where the program's own bound has to expire, either the other thread
 * is held (hold_here) or suspended, or the program's tick count jumps past every bound as soon as time_jump(),
 * asked at each read by the test's thread, returns 1. */
#define ALIVE_MS 30000u
static int (*time_jump)(void);
static unsigned tick_reads; /* reads by the test's thread since jump_when() */
static ULONGLONG time_jumped;
static void jump_when(int (*when)(void)) { tick_reads = 0; time_jump = when; }
/* While time_hold() returns 1 the tick count stands still for the test's thread, for ALIVE_MS at most. */
static int (*time_hold)(void);
static ULONGLONG held_from;
static ULONGLONG WINAPI sim_ticks(void)
{
    if (time_hold && GetCurrentThreadId() == helper_test_thread) {
        const ULONGLONG now = GetTickCount64();
        if (!time_hold()) held_from = 0;
        else {
            if (!held_from) held_from = now;
            if (now - held_from < ALIVE_MS) return held_from + time_jumped;
        }
    }
    if (time_jump && GetCurrentThreadId() == helper_test_thread) {
        ++tick_reads;
        if (time_jump()) { time_jump = NULL; time_jumped += 2ull * ALIVE_MS; }
    }
    return GetTickCount64() + time_jumped;
}
static int second_read(void) { return tick_reads > 1; } /* the first one is the start of the program's wait */
static HANDLE peer_held, release_peer;
/* Held until release_peer is set; after ALIVE_MS it goes on, so that a program that waits for it without a
 * bound of its own fails a check instead of never ending. */
static void hold_here(void) { SetEvent(peer_held); WaitForSingleObject(release_peer, ALIVE_MS); }
static int is_held(void) { return WaitForSingleObject(peer_held, 0) == WAIT_OBJECT_0; }
static int hold_over(void) { return ResetEvent(release_peer) && ResetEvent(peer_held); }
/* Suspends a running thread; it stands still when this returns, because its context can be read only then. */
static int freeze(HANDLE thread)
{
    CONTEXT c;
    c.ContextFlags = CONTEXT_CONTROL;
    return SuspendThread(thread) == 0 && GetThreadContext(thread, &c);
}
static volatile UINT8 *g_protect_page; /* hvbench.c's */
/* The first helper of tlb_remote_protect has written its line since the first read after the call that took nothing */
static int helper_wrote(void)
{
    static UINT64 seen;
    const UINT64 now = *(volatile UINT64 *)g_protect_page;
    if (tick_reads == 1) seen = now;
    return now != seen;
}
static int silent_protect; /* VirtualProtect succeeds and changes nothing */
static BOOL counted_protect(void *page, SIZE_T size, DWORD flags, DWORD *old)
{
    ++protects;
    protects_readonly += flags == PAGE_READONLY;
    if (silent_protect) {
        if (flags == PAGE_READONLY) jump_when(helper_wrote);
        return TRUE;
    }
    return VirtualProtect(page, size, flags, old);
}
static void counted_flush(void) { ++flushes; FlushProcessWriteBuffers(); }
/* a page that is decommitted has been written before */
static BOOL counted_free(void *page, SIZE_T size, DWORD type)
{
    if (type == MEM_DECOMMIT && page) decommits_written += *(volatile UINT8 *)page == 1;
#pragma warning(suppress: 28160 6250) /* the program's own arguments */
    return VirtualFree(page, size, type);
}
static DWORD_PTR helper_masks;     /* affinity masks set on any other thread, OR-ed */
static DWORD_PTR set_affinity(HANDLE thread, DWORD_PTR mask)
{
    if (thread != GetCurrentThread() || GetCurrentThreadId() != helper_test_thread) helper_masks |= mask;
    else main_mask = mask;
    if (hold_helper && thread != GetCurrentThread()) {
        hold_helper = 0;
        SuspendThread(thread);
        DuplicateHandle(GetCurrentProcess(), thread, GetCurrentProcess(), &failed_peer, 0, FALSE, DUPLICATE_SAME_ACCESS);
    }
    if (refuse_affinity && thread != GetCurrentThread()) {
        DuplicateHandle(GetCurrentProcess(), thread, GetCurrentProcess(), &failed_peer, SYNCHRONIZE, FALSE, 0);
        return 0;
    }
    return SetThreadAffinityMask(thread, mask);
}
/* The handover of context_switch_same_vp and ipi_wake_pingpong. stuck_peer: the next helper that comes here
 * is not heard of again until release_peer is set, and then finds its events gone. The round it leaves
 * unanswered does not return before it is held: a helper that starts only after the stop would end cleanly. */
static volatile int stuck_peer;
static volatile int stuck_at_end; /* the helper answers every round, but does not end when it is told to */
static volatile LONG g_switch_stop; /* hvbench.c's */
/* qpc_manual: the guest QPC stands at qpc_manual_at and moves only when sim_delay() or handover() moves it */
static int qpc_manual;
static LONGLONG qpc_manual_at;
static UINT64 g_qpc_hz; /* hvbench.c's */
static unsigned late_round; /* handovers of the test's thread up to the last of three slow ones (handover) */
static unsigned endless_rounds; /* handovers the test's thread asked for without a bound; they get ALIVE_MS */
static DWORD WINAPI handover(HANDLE signal, HANDLE wait, DWORD ms, BOOL alertable)
{
    const int main_side = GetCurrentThreadId() == helper_test_thread;
    DWORD result;
    if (stuck_peer && !main_side) {
        stuck_peer = 0;
        hold_here();
        return WAIT_FAILED;
    }
    if (main_side && ms == INFINITE) { ++endless_rounds; ms = ALIVE_MS; }
    if (late_round && main_side) { /* with qpc_manual: one round just below the bound of 1 ms, one just above it, one far above it */
        const unsigned us = --late_round == 50 ? 900 : late_round == 20 ? 1100 : late_round == 0 ? 15000 : 0;
        qpc_manual_at += (LONGLONG)(g_qpc_hz * us / 1000000u);
    }
    if (stuck_at_end && main_side) ms = ALIVE_MS; /* these rounds are answered; only the end is not */
    result = SignalObjectAndWait(signal, wait, ms, alertable);
    if (stuck_peer && main_side && result == WAIT_TIMEOUT) WaitForSingleObject(peer_held, ALIVE_MS);
    if (stuck_at_end && !main_side && g_switch_stop) {
        stuck_at_end = 0;
        hold_here();
    }
    return result;
}
static void *allocate(void *address, SIZE_T bytes, DWORD flags, DWORD protection)
{
    if (limit_large && (flags & MEM_LARGE_PAGES)) {
        if (bytes > 4096) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
        flags &= ~MEM_LARGE_PAGES;
    }
    return VirtualAlloc(address, bytes, flags, protection);
}
/* ---- the simulated guest clocks ---- */
static DWORD main_thread;          /* the benchmark's own thread; the cross-processor peer is another */
static UINT64 tsc_back_total;      /* ticks the guest TSC has been set back so far */
static int tsc_frozen;             /* the guest TSC stopped at tsc_frozen_at */
static UINT64 tsc_frozen_at;
static int cross_skew;             /* 1: the guest TSC of every thread but main_thread lags by 10^9 ticks;
                                    * 2: that of main_thread lags instead; 3: the guest QPC of every thread
                                    * but main_thread lags by 10^7 ticks */
static volatile int cross_stall;   /* the next RDTSC of a thread other than main_thread is held first */
static int qpc_slow;               /* the guest QPC runs 3 % slower than the workstation's since qpc_slow_from */
static LONGLONG qpc_slow_from, qpc_slow_base; /* ... and has lost qpc_slow_base ticks in earlier steps and spans */
static LONGLONG real_qpc(void)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}
static BOOL WINAPI sim_qpc(LARGE_INTEGER *out);
/* The samples of qpc_read's loop (HVB_QPC_SAMPLE in hvbench.c; the harness reads go through sim_qpc).
 * A call of the loop is the run of samples between two harness reads; calibration doubles the count,
 * so once two calls in a row had the same count, the next one is a timed batch.
 * qpc_back_in_batch: in the middle of such a call the QPC is set back for good, one sample to 1000
 *   ticks below its predecessor; qpc_freeze_in_batch: during one such call every sample reads the
 *   value of its first one (the QPC stood still for that batch; the harness reads around it run). */
static int qpc_back_in_batch, qpc_freeze_in_batch, qpc_frozen;
static UINT64 qpc_call_samples, qpc_previous_calls[2];
static LONGLONG qpc_last_sample, qpc_frozen_at;
static BOOL WINAPI sim_qpc_sample(LARGE_INTEGER *out)
{
    int timed = qpc_previous_calls[0] && qpc_previous_calls[0] == qpc_previous_calls[1];
    sim_qpc(out);
    if (!qpc_call_samples && timed && qpc_freeze_in_batch) { qpc_frozen = 1; qpc_frozen_at = out->QuadPart; qpc_freeze_in_batch = 0; }
    if (qpc_frozen) out->QuadPart = qpc_frozen_at;
    if (timed && qpc_back_in_batch && qpc_call_samples == qpc_previous_calls[0] / 2) {
        qpc_slow_base += out->QuadPart - (qpc_last_sample - 1000);
        out->QuadPart = qpc_last_sample - 1000;
        qpc_back_in_batch = 0;
    }
    ++qpc_call_samples;
    qpc_last_sample = out->QuadPart;
    return TRUE;
}
static BOOL WINAPI sim_qpc(LARGE_INTEGER *out)
{
    LONGLONG now = real_qpc();
    if (qpc_manual) { out->QuadPart = qpc_manual_at; return TRUE; }
    out->QuadPart = now - qpc_slow_base - (qpc_slow ? (now - qpc_slow_from) * 3 / 100 : 0);
    if (cross_skew == 3 && GetCurrentThreadId() != main_thread) out->QuadPart -= 10000000;
    return TRUE;
}
static UINT64 g_clock_reads; /* hvbench.c's count of harness reads (a tentative definition of the same object) */
/* run_gap_ms: the harness QPC read that follows the program's first harness read (in a run without
 * windows, the run's first QPC read, after its outer TSC read) sleeps this long after taking its value, so
 * the run's QPC span holds a gap that its inner TSC span does not and its outer TSC span does. */
static DWORD run_gap_ms;
/* A harness QPC read: it ends a call of the sampling loop */
static BOOL WINAPI sim_harness_qpc(LARGE_INTEGER *out)
{
    if (qpc_call_samples) {
        qpc_previous_calls[1] = qpc_previous_calls[0];
        qpc_previous_calls[0] = qpc_call_samples;
        qpc_call_samples = 0;
        qpc_frozen = 0;
    }
    sim_qpc(out);
    if (run_gap_ms && g_clock_reads == 1) { Sleep(run_gap_ms); run_gap_ms = 0; }
    return TRUE;
}
static void qpc_slow_start(void) { qpc_slow_from = real_qpc(); qpc_slow = 1; }
static void qpc_slow_stop(void)
{
    qpc_slow_base += (real_qpc() - qpc_slow_from) * 3 / 100;
    qpc_slow = 0;
}
static UINT64 sim_rdtsc(void)
{
    UINT64 now;
    if (cross_stall && GetCurrentThreadId() != main_thread) { cross_stall = 0; hold_here(); }
    now = __rdtsc() - tsc_back_total;
    if (tsc_frozen) return tsc_frozen_at;
    if ((cross_skew == 1 || cross_skew == 2) && (GetCurrentThreadId() == main_thread) == (cross_skew == 2))
        now -= 1000000000ull;
    return now;
}
/* sim_cpus: the processors the program sees; with 1 its affinity mask holds only the lowest */
static unsigned sim_cpus = 1;
static BOOL sim_process_affinity(HANDLE process, PDWORD_PTR process_mask, PDWORD_PTR system_mask)
{
    BOOL ok = GetProcessAffinityMask(process, process_mask, system_mask);
    if (ok && sim_cpus == 1) *process_mask &= (DWORD_PTR)0 - *process_mask;
    return ok;
}
static void sim_system_info(SYSTEM_INFO *info)
{
    GetSystemInfo(info);
    info->dwNumberOfProcessors = sim_cpus;
}
/* ---- the calls of timer_wait_500us ----
 * The program looks them up by name (sim_proc). They are counted and passed on to Windows. With
 * qpc_manual the wait returns at once and moves the guest QPC by delay_ticks, once, so that a case
 * sets the exact length of a batch. */
static LONG (NTAPI *real_delay)(BOOLEAN, PLARGE_INTEGER);
static UINT (WINAPI *real_period_begin)(UINT), (WINAPI *real_period_end)(UINT);
static unsigned delay_calls, delay_other; /* waits; of these, not "500 us from now, not alertable" */
static LONGLONG delay_ticks;
static unsigned delay_fail; /* with qpc_manual: this many of the next waits return an error */
static unsigned period_begins, period_ends, period_other; /* requests, releases; of these, not 1 ms */
static int period_refused;
static LONG NTAPI sim_delay(BOOLEAN alertable, PLARGE_INTEGER due)
{
    ++delay_calls;
    if (alertable || due->QuadPart != -5000) ++delay_other;
    if (!qpc_manual) return real_delay(alertable, due);
    qpc_manual_at += delay_ticks;
    delay_ticks = 0;
    if (delay_fail) { --delay_fail; return (LONG)0xC0000001L; } /* STATUS_UNSUCCESSFUL */
    return 0;
}
static UINT WINAPI sim_period_begin(UINT ms)
{
    if (period_refused) return 97; /* TIMERR_NOCANDO */
    ++period_begins; period_other += ms != 1;
    return real_period_begin(ms);
}
static UINT WINAPI sim_period_end(UINT ms)
{
    ++period_ends; period_other += ms != 1;
    return real_period_end(ms);
}
static FARPROC sim_proc(HMODULE module, const char *name)
{
    FARPROC found = GetProcAddress(module, name);
    if (!strcmp(name, "NtDelayExecution")) { real_delay = (LONG (NTAPI *)(BOOLEAN, PLARGE_INTEGER))(void *)found; return (FARPROC)sim_delay; }
    if (!strcmp(name, "timeBeginPeriod")) { real_period_begin = (UINT (WINAPI *)(UINT))(void *)found; return (FARPROC)sim_period_begin; }
    if (!strcmp(name, "timeEndPeriod")) { real_period_end = (UINT (WINAPI *)(UINT))(void *)found; return (FARPROC)sim_period_end; }
    return found;
}
#define GetProcAddress sim_proc
#define GetProcessAffinityMask sim_process_affinity
#define GetSystemInfo sim_system_info
#define HVB_RDTSC() sim_rdtsc()
#define HVB_QPC_SAMPLE(now) sim_qpc_sample(now)
#define QueryPerformanceCounter sim_harness_qpc
#define VirtualProtect counted_protect
#define SetThreadAffinityMask set_affinity
#define SignalObjectAndWait handover
#define GetTickCount64 sim_ticks
#define FlushProcessWriteBuffers counted_flush
#define VirtualFree counted_free
#define VirtualAlloc allocate
#define hvb_wire sim_wire
#define hvb_cpuid_loop sim_cpuid_loop
#define hvb_rdtsc_lfence_loop sim_rdtsc_lfence_loop
#define hvb_rdtscp_loop sim_rdtscp_loop
#define main hvbench_main
#include "../guest/hvbench.c"
#undef main
#undef hvb_wire
/* the routine of hvbench.asm, under its own name */
UINT64 hvb_wire(UINT64 rcx_packed, UINT64 rdx_operand, UINT64 r8_operand, UINT64 r11_tag, UINT64 *out_r10,
                UINT64 by_vmmcall);
/* the real hvwire.c; its names that hvbench.c or this file have too are renamed */
#define main hvwire_main
#define wire_pack hvwire_pack
#define g_log hvwire_log
#define g_by_vmmcall hvwire_by_vmmcall
#define emit hvwire_emit
#define step hvwire_step
#include "../guest/hvwire.c"
#undef main
#undef wire_pack
#undef g_log
#undef g_by_vmmcall
#undef emit
#undef step
#undef VirtualAlloc
#undef SignalObjectAndWait
#undef GetTickCount64
#undef FlushProcessWriteBuffers
#undef VirtualFree
#undef SetThreadAffinityMask
#undef VirtualProtect
#undef QueryPerformanceCounter
#undef GetProcessAffinityMask
#undef GetSystemInfo
#undef GetProcAddress
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

static StockHvStats stock_wire_stats; /* names used by the STOCK_XPROF_* hook macros */
static StockHvSession session;
static StockXprofTimeline timeline[2]; /* of each vCPU (StockVcpu.xprof) */
static StockXprofTimeline *const timelines[2] = { &timeline[0], &timeline[1] };
static CRITICAL_SECTION board_lock;    /* held from an exit to the next entry, as by the run loop */
static unsigned exiting;               /* the vCPU whose exit holds it */
static UINT64 total_askers;            /* bit k: vCPU k sent a LATCH_TOTAL */
static struct { UINT64 last_clock; } run_storage, *run = &run_storage;
static char serial[1 << 20];
static size_t serial_len;
static int hv_present, slot33_refused;
static UINT64 steal_at, refuse_from, wire_calls, last_count_rcx, accepted_receipts;
static UINT64 lose_count_at;  /* wire request from which two slot-32 requests in a row are refused */
static unsigned lose_counts;
static UINT64 rdtscp_under_hv; /* RDTSCP executed although the virtual CPU does not offer it (#UD on the bench) */
/* Clock faults a case injects into the simulated guest clocks (sim_qpc, sim_rdtsc). The simulated
 * hvb_rdtsc_lfence_loop and hvb_rdtscp_loop below replace the assembly loops and count the backward samples
 * themselves (hvb_rdtscp_loop only without the simulated hypervisor; under it the row is unsupported and the
 * loop returns 0). The compare in lab/guest/hvbench.asm executes in every real run; its backward branch is
 * exercised only by a boot of the firmware's clock-fault image (firmware/stock_clock_fault.h, build word
 * clock-fault), and only in the rdtsc_lfence loop: that image alters RDTSC values, and RDTSCP is not offered
 * under the hypervisor. No test or image feeds a backward sample to the rdtscp loop, here or on the bench.
 * The QPC faults below go through sim_qpc into work_qpc, whose compare is the program's own C code.
 * tsc_back_in_batch  the simulated guest TSC is set back once, so that one sample of the simulated
 *                    rdtsc_lfence loop lies 1000 ticks below its predecessor, in the middle of the
 *                    first timed batch: the first call whose count repeats the previous call's
 *                    (calibration doubles the count);
 * tsc_back_in_calibration  the same in the middle of the row's first call, which is a calibration
 *                    call (the timed batches are separate calls that follow calibration);
 * tsc_back_at        at this wire request the TSC is set back by 10^9 ticks, between two batches;
 * tsc_freeze         the TSC stops at the first rdtsc_lfence call and stays stopped;
 * tsc_edge           in the first timed rdtsc_lfence batch the TSC is set back by about 10^5 ticks
 *                    for good, 1 just before its first sample (that sample lies below the harness
 *                    read before the loop), 2 just after its last (that sample lies above the
 *                    harness read after the loop); the batch lasts far longer, so no later read
 *                    lies below the previous one;
 * slow_qpc_from/to   the QPC runs 3 % slower from wire request slow_qpc_from to slow_qpc_to. */
static int tsc_back_in_batch, tsc_back_in_calibration, tsc_freeze, tsc_edge;
static UINT64 rdtsc_previous_count, tsc_back_at, slow_qpc_from, slow_qpc_to;

/* The virtual CPU of the lab hypervisor does not offer RDTSCP (firmware/stock_cpu_exit.h):
 * CPUID Fn8000_0001_EDX[27] reads 0 under the simulated hypervisor. Under it the program's
 * extended leaves are answered from the hypervisor's own table (firmware/stock_exit_cpuid.h),
 * whose highest extended leaf is 8000_0008h; a leaf above the highest one it reports is counted
 * in cpuid_beyond_max (the real hypervisor answers or stops; the program must not ask). */
static UINT64 cpuid_beyond_max;
static void sim_cpuid(int regs[4], unsigned leaf)
{
    static const StockCpuidImage machine = {0}; /* the leaves the board takes from the machine: no name, no caches */
    uint32_t word[4];
    if (!hv_present || leaf < 0x80000000u) { __cpuid(regs, (int)leaf); return; }
    (void)stock_cpuid_answer(&machine, 0x80000000u, 0, 0, 1, word);
    if (leaf > word[0]) ++cpuid_beyond_max;
    (void)stock_cpuid_answer(&machine, leaf, 0, 0, 1, word);
    for (unsigned i = 0; i < 4; ++i) regs[i] = (int)word[i];
}
static UINT64 spoil_log_at;   /* wire request at which one write to the benchmark's log file fails */
static const char *bench_log; /* the running benchmark's log file */
static int retire_after_end;  /* at the retire request that file, read back from disk, already ended the run */
static char log_text[1 << 20];

static void stock_uart(const char *s)
{
    size_t n = strlen(s);
    if (serial_len + n < sizeof serial) { memcpy(serial + serial_len, s, n); serial_len += n; serial[serial_len] = 0; }
}
static void stock_uart_hex(UINT64 v)
{
    char b[17];
    snprintf(b, sizeof b, "%016llX", v);
    stock_uart(b);
}

/* One failed write on the benchmark's log: its descriptor is closed for the
 * length of one flush, so those bytes are lost, and then put back, so every
 * later write and the final flush succeed. The hole stays in the file. */
static void quiet_invalid_parameter(const wchar_t *e, const wchar_t *fn, const wchar_t *file, unsigned line, uintptr_t r)
{
    (void)e; (void)fn; (void)file; (void)line; (void)r;
}
static void lose_one_log_write(void)
{
    int fd = _fileno(g_log), keep;
    _invalid_parameter_handler previous;
    fflush(g_log);
    keep = _dup(fd);
    previous = _set_invalid_parameter_handler(quiet_invalid_parameter); /* the CRT reports the closed descriptor */
    _close(fd);
    fputs("HVBENCH lost-line\n", g_log);
    fflush(g_log);
    _set_invalid_parameter_handler(previous);
    _dup2(keep, fd);
    _close(keep);
}

/* The hypervisor's reference clock: this workstation's QPC in 100 ns units (as the run loop reads the
 * outer partition reference counter). Never the guest's QPC, which a case may slow down. */
static UINT64 sim_reference(void)
{
    LARGE_INTEGER hz;
    UINT64 now = (UINT64)real_qpc();
    QueryPerformanceFrequency(&hz);
    return now / (UINT64)hz.QuadPart * 10000000ull + now % (UINT64)hz.QuadPart * 10000000ull / (UINT64)hz.QuadPart;
}

static unsigned current_vcpu(void)
{
    DWORD_PTR mask = 0, system_mask = 0;
    if (sim_cpus == 1) return 0;
    GetProcessAffinityMask(GetCurrentProcess(), &mask, &system_mask);
    return (((DWORD_PTR)1 << GetCurrentProcessorNumber()) & (mask & (0 - mask))) == 0;
}
/* one simulated #VMEXIT in run-loop order: lock, counter, EXIT hook, reference sample, ... ENTER hook */
static void exit_begin(UINT64 code)
{
    const unsigned v = current_vcpu();
    const UINT64 exit_tsc = STOCK_XPROF_TSC();
    EnterCriticalSection(&board_lock);
    exiting = v;
    ++stock_wire_stats.exits;
    STOCK_XPROF_EXIT_LOCKED(&timeline[v], code, exit_tsc, STOCK_XPROF_TSC());
    run->last_clock = sim_reference();
}
static void exit_end(void)
{
    STOCK_XPROF_ENTER(&timeline[exiting], &run->last_clock);
    LeaveCriticalSection(&board_lock);
}

static UINT64 sim_by_vmmcall[2]; /* simulated requests so far: [0] carried by CPUID, [1] by VMMCALL */
static int sim_real;             /* carrier_cases(): every request goes to the routine of hvbench.asm */
UINT64 sim_wire(UINT64 rcx_packed, UINT64 rdx_operand, UINT64 r8_operand, UINT64 r11_tag, UINT64 *out_r10,
                UINT64 by_vmmcall)
{
    UINT64 rax = 1, rcx = rcx_packed, rdx = rdx_operand, r8 = r8_operand, r10 = HV_WIRE_SENTINEL, r11 = r11_tag;
    ++sim_by_vmmcall[by_vmmcall != 0];
    /* nobody below: the real routine executes VMMCALL, which raises #UD here, through this frame */
    if (sim_real || (!hv_present && by_vmmcall))
        return hvb_wire(rcx_packed, rdx_operand, r8_operand, r11_tag, out_r10, by_vmmcall);
    if (hv_present) {
        if (rcx_packed == stock_wire_pack(HV_WIRE_SLOT_SESSION, 0, 1)) { /* the retire: the watcher's end marker */
            FILE *f = fopen(bench_log, "rb");
            size_t n = f ? fread(log_text, 1, sizeof log_text - 1, f) : 0;
            if (f) fclose(f);
            log_text[n] = 0;
            /* shows the order (END written and flushed, then retire), not that the bytes survive a
             * power cut: a second handle in this process reads through the same file cache */
            retire_after_end = strstr(log_text, "\nHVBENCH_END v=1 result=") != NULL;
        }
        if (++wire_calls == steal_at) { session.tag ^= 1; } /* another client took the single session */
        if (wire_calls == tsc_back_at) tsc_back_total += 1000000000ull;
        if (wire_calls == slow_qpc_from) qpc_slow_start();
        if (wire_calls == slow_qpc_to) qpc_slow_stop();
        if (wire_calls == spoil_log_at) lose_one_log_write();
        if (lose_count_at && wire_calls == lose_count_at) lose_counts = 2;
        exit_begin(by_vmmcall ? 0x81 : 0x72);
        if (rcx >> 58 == HV_WIRE_SLOT_EXIT_PROFILE && (rcx & 0xfffffffffull) == STOCK_XPROF_OP_LATCH_TOTAL)
            total_askers |= 1ull << exiting;
        if (lose_counts && rcx >> 58 == HV_WIRE_SLOT_DIAG) {
            /* a count request and its retry after the re-establish are both refused */
            --lose_counts; ++stock_wire_stats.wire_requests; r10 = HV_WIRE_REJECTED; rax = HV_WIRE_FAILURE;
        } else
        if ((slot33_refused || (refuse_from && wire_calls >= refuse_from)) && rcx >> 58 == HV_WIRE_SLOT_EXIT_PROFILE) {
            /* a hypervisor built with HV_WITH_EXIT_PROFILE=0: consumed, REJECTED, nothing else changes */
            ++stock_wire_stats.wire_requests; r10 = HV_WIRE_REJECTED; rax = HV_WIRE_FAILURE;
        } else if (!stock_wire_dispatch(&rax, &rcx, &rdx, &r8, &r10, &r11, 3, &session, &stock_wire_stats,
                                        &timeline[exiting]))
            rax = 0x00b40f40; /* the machine's signature, as without the hypervisor below */
        if (r10 == HV_WIRE_ACCEPTED) {
            ++accepted_receipts;
            if (rcx_packed >> 58 == HV_WIRE_SLOT_DIAG) last_count_rcx = rcx_packed;
        }
        if (r10 != HV_WIRE_SENTINEL) { /* the run loop's receipt line (stock_uefi.h), same field order */
            stock_uart("HV:WIRE:RCX="); stock_uart_hex(rcx_packed);
            stock_uart(":R10="); stock_uart_hex(r10); stock_uart(":RAX="); stock_uart_hex(rax);
            stock_uart(":CPL="); stock_uart_hex(3); stock_uart(":CR3="); stock_uart_hex(0x1000);
            if (sim_cpus > 1) { stock_uart(":V="); stock_uart_hex(exiting); }
            stock_uart("\r\n");
        }
        exit_end();
    } else rax = 0x00b40f40;
    *out_r10 = r10;
    return rax;
}
/* qpc_lag_in_batch: during the first timed batch of the first row that calls this loop (cpuid_leaf0: the
 * first call whose count repeats the previous call's; calibration doubles the count), the simulated guest
 * QPC loses 5 % of the call's duration while the TSC runs on; no clock row, so no sample sees it. */
static int qpc_lag_in_batch;
static UINT64 cpuid_previous_count;
UINT64 hvb_cpuid_loop(UINT32 leaf, UINT64 count)
{
    UINT64 i, result = count * (leaf + 6u);
    LONGLONG start = real_qpc();
    int lag = qpc_lag_in_batch && count == cpuid_previous_count;
    ++cpuid_loops;
    cpuid_previous_count = count;
    if (hv_present) for (i = 0; i < count; ++i) { exit_begin(0x72); exit_end(); }
    else {
        /* A no-op control rounded down to 0.000 ns per unit. Execute each real instruction. */
        int regs[4];
        for (result = 0, i = 0; i < count; ++i) { __cpuid(regs, (int)leaf); result += (unsigned)regs[0]; }
    }
    if (lag) { qpc_slow_base += (real_qpc() - start) * 5 / 100; qpc_lag_in_batch = 0; }
    return result;
}
/* Replaces the assembly loop with its contract, with and without the simulated hypervisor: RAX = samples
 * lower than their predecessor in this call, computed here, not by the compare in hvbench.asm;
 * first_last receives the first and the last sample (count > 0). Under the simulated hypervisor every
 * sample is an RDTSC exit; without it each is LFENCE and the workstation's RDTSC less any injected step. */
UINT64 hvb_rdtsc_lfence_loop(UINT64 count, UINT64 first_last[2])
{
    UINT64 i, sample, previous = 0, backward = 0;
    int step = (tsc_back_in_batch && count == rdtsc_previous_count) || (tsc_back_in_calibration && !rdtsc_previous_count);
    int edge = tsc_edge && count == rdtsc_previous_count ? tsc_edge : 0;
    ++rdtsc_loops;
    rdtsc_previous_count = count;
    if (tsc_freeze && !tsc_frozen) { tsc_frozen_at = sim_rdtsc(); tsc_frozen = 1; }
    if (edge == 1) { tsc_back_total += 100000u; tsc_edge = 0; }
    for (i = 0; i < count; ++i) {
        if (hv_present) { exit_begin(0x6e); exit_end(); }
        else _mm_lfence();
        if (step && i == count / 2) { /* this sample is 1000 below the previous one, and so is the clock */
            sample = previous - 1000u;
            tsc_back_total = __rdtsc() - sample;
            tsc_back_in_batch = tsc_back_in_calibration = 0;
        } else sample = sim_rdtsc();
        if (!i) first_last[0] = sample;
        backward += sample < previous;
        previous = sample;
    }
    if (count) first_last[1] = previous;
    if (edge == 2) { tsc_back_total += 100000u; tsc_edge = 0; }
    return backward;
}
/* Replaces the assembly loop. Without the simulated hypervisor it has the loop's contract (backward count
 * computed here, first and last sample), with the workstation's RDTSCP; no case injects a backward sample.
 * Under the simulated hypervisor it is never called (the row is unsupported there): it counts the call in
 * rdtscp_under_hv and returns 0 without writing first_last. */
UINT64 hvb_rdtscp_loop(UINT64 count, UINT64 first_last[2])
{
    UINT64 i, sample, previous = 0, backward = 0;
    unsigned aux;
    if (hv_present) { rdtscp_under_hv += count; return 0; } /* never called: the row is unsupported there */
    for (i = 0; i < count; ++i) {
        (void)__rdtscp(&aux);
        sample = sim_rdtsc();
        if (!i) first_last[0] = sample;
        backward += sample < previous;
        previous = sample;
    }
    if (count) first_last[1] = previous;
    return backward;
}

/* ---- the two carriers, on the real request routines ---- */
UINT64 hvt_keeps(const void *routine, const UINT64 args[6], UINT64 *rax); /* hvbench_wire_regs.asm */
/* PLAY_UD leaves the #UD to the program's own handler. PLAY_UD_UNWIND does for a direct call what that
 * handler's unwinding does: it leaves the routine by its unwind data alone, back to the caller. */
enum { PLAY_ACCEPTED, PLAY_REJECTED, PLAY_RAX, PLAY_UD, PLAY_UD_UNWIND };
enum { BY_CPUID, BY_VMMCALL };
#define RAX_CHANGED 0x00000001ffffffffull /* low half FFFFFFFFh, as VMware leaves it */
static struct {
    int play;
    UINT8 *site[2][2];   /* [routine][carrier]: the instruction; routine 0 of hvbench.asm, 1 of hvwire.asm */
    unsigned seen[2];    /* instructions executed, by carrier */
    UINT64 rax, rbx, rcx, rdx, r8, r10, r11; /* as the latest one found them */
} stub;
static LONG CALLBACK play_below(EXCEPTION_POINTERS *e)
{
    CONTEXT *c = e->ContextRecord;
    int routine, by;
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION) return EXCEPTION_CONTINUE_SEARCH;
    for (routine = 0; routine < 2; ++routine)
        for (by = 0; by < 2; ++by)
            if (c->Rip == (UINT_PTR)stub.site[routine][by]) goto found;
    return EXCEPTION_CONTINUE_SEARCH;
found:
    ++stub.seen[by];
    stub.rax = c->Rax; stub.rbx = c->Rbx; stub.rcx = c->Rcx; stub.rdx = c->Rdx;
    stub.r8 = c->R8; stub.r10 = c->R10; stub.r11 = c->R11;
    if (stub.play == PLAY_UD) return EXCEPTION_CONTINUE_SEARCH;
    if (stub.play == PLAY_UD_UNWIND) {
        DWORD64 base, frame;
        void *data;
        PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c->Rip, &base, NULL);
        if (!f) return EXCEPTION_CONTINUE_SEARCH;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c->Rip, f, c, &data, &frame, NULL);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (by == BY_CPUID) c->Rbx = c->Rcx = c->Rdx = 0x5a5a5a5a; /* CPUID writes them */
    if (stub.play == PLAY_RAX) c->Rax = RAX_CHANGED;
    else {
        c->R10 = stub.play == PLAY_ACCEPTED ? HV_WIRE_ACCEPTED : HV_WIRE_REJECTED;
        c->Rax = stub.play == PLAY_ACCEPTED ? HV_WIRE_ACK : HV_WIRE_FAILURE;
    }
    c->Rip += by == BY_CPUID ? 2 : 3;
    return EXCEPTION_CONTINUE_EXECUTION;
}
/* The only two bytes @second 0Fh or three bytes 0F 01 D9 of a routine. */
static UINT8 *instruction_in(const void *routine, int by)
{
    UINT8 *at = (UINT8 *)routine;
    unsigned i;
    for (i = 0; i < 64; ++i)
        if (at[i] == 0x0f && (by == BY_CPUID ? at[i + 1] == 0xa2 : at[i + 1] == 0x01 && at[i + 2] == 0xd9)) return at + i;
    return NULL;
}
/* @play: UD2 in place of the instruction (NOP behind it for the third byte of VMMCALL), else the instruction. */
static int patch(UINT8 *at, int by, int play)
{
    DWORD old, unused;
    const SIZE_T n = by == BY_CPUID ? 2 : 3;
    if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) return 0;
    at[1] = play ? 0x0b : by == BY_CPUID ? 0xa2 : 0x01;
    if (by == BY_VMMCALL) at[2] = play ? 0x90 : 0xd9;
    return VirtualProtect(at, n, old, &unused) && FlushInstructionCache(GetCurrentProcess(), at, n);
}
static int carrier_cases(const char *log_path)
{
    static const UINT64 answer_rax[] = { HV_WIRE_ACK, HV_WIRE_FAILURE, RAX_CHANGED, 1, 1 };
    static const UINT64 answer_r10[] = { HV_WIRE_ACCEPTED, HV_WIRE_REJECTED, HV_WIRE_SENTINEL, HV_WIRE_SENTINEL, 0 };
    static const int answer_state[] = { WIRE_OK, WIRE_REJECTED, WIRE_NOHV, WIRE_NOHV };
    static const int answer_code[] = { 0, 1, 2, 2 };
    static const char *const answer_name[] = { "ACCEPTED", "REJECTED", "NOHV", "NOHV" };
    static const char *const results[] = { "PASS", "FAIL", "NOHV", "NOHV" };
    const void *const routines[2] = { (const void *)hvb_wire, (const void *)hv_wire };
    void *handler;
    int routine, by, play;

    for (routine = 0; routine < 2; ++routine)
        for (by = 0; by < 2; ++by) CHECK((stub.site[routine][by] = instruction_in(routines[routine], by)) != NULL);
    for (routine = 0; routine < 2; ++routine)
        for (by = 0; by < 2; ++by) CHECK(patch(stub.site[routine][by], by, 1));
    CHECK((handler = AddVectoredExceptionHandler(1, play_below)) != NULL);

    /* the routines: the request's registers, the answer, and every kept register on every way */
    for (routine = 0; routine < 2; ++routine)
        for (by = 0; by < 2; ++by)
            for (play = PLAY_ACCEPTED; play <= PLAY_UD_UNWIND; ++play) {
                UINT64 r10 = 0, rax = 0, args[6] = { 0x1111, 0x2222, 0x3333, 0x4444, 0, 0 };
                if (play == PLAY_UD || (play == PLAY_UD_UNWIND && by == BY_CPUID)) continue;
                args[4] = (UINT64)&r10; args[5] = (UINT64)by;
                stub.play = play; stub.seen[0] = stub.seen[1] = 0;
                CHECK(hvt_keeps(routines[routine], args, &rax) == 0);
                CHECK(stub.seen[by] == 1 && stub.seen[!by] == 0);
                CHECK(stub.rax == 1 && stub.rcx == 0x1111 && stub.rdx == 0x2222 && stub.r8 == 0x3333 &&
                      stub.r11 == 0x4444 && stub.r10 == HV_WIRE_SENTINEL);
                CHECK(rax == answer_rax[play] && r10 == answer_r10[play]); /* a fault writes no out_r10 */
            }

    /* hvbench.c's one request function over its routine */
    sim_real = 1;
    for (by = 0; by < 2; ++by)
        for (play = PLAY_ACCEPTED; play <= PLAY_UD; ++play) {
            UINT64 rax = 0;
            if (play == PLAY_UD && by == BY_CPUID) continue;
            stub.play = play; stub.seen[0] = stub.seen[1] = 0;
            g_by_vmmcall = by;
            CHECK(wire_raw(0x1111, 0x2222, 0x3333, &rax) == answer_state[play]);
            CHECK(stub.seen[by] == 1 && stub.seen[!by] == 0 && rax == answer_rax[play]);
        }
    g_by_vmmcall = 0; g_requests = 0; sim_real = 0;

    /* hvwire.exe with each carrier and each answer */
    for (by = 0; by < 2; ++by)
        for (play = PLAY_ACCEPTED; play <= PLAY_UD; ++play) {
            char *argv[] = { "hvwire", (char *)log_path, "--vmmcall", 0 };
            char want[64];
            FILE *f;
            size_t n;
            if (play == PLAY_UD && by == BY_CPUID) continue;
            stub.play = play; stub.seen[0] = stub.seen[1] = 0;
            CHECK(hvwire_main(by == BY_VMMCALL ? 3 : 2, argv) == answer_code[play]);
            CHECK(stub.seen[by] == 3 && stub.seen[!by] == 0);
            CHECK((f = fopen(log_path, "r")) != NULL);
            n = fread(log_text, 1, sizeof log_text - 1, f);
            fclose(f);
            log_text[n] = 0;
            snprintf(want, sizeof want, " %s\nhvwire diag ", answer_name[play]);
            CHECK(strstr(log_text, want));
            snprintf(want, sizeof want, "hvwire-v5 result=%s\n", results[play]);
            CHECK(strstr(log_text, want));
        }
    {
        char *bad[] = { "hvwire", "--vmcall", 0, 0 };
        stub.seen[0] = stub.seen[1] = 0;
        CHECK(hvwire_main(2, bad) == 1 && !stub.seen[0] && !stub.seen[1]);
        bad[1] = (char *)log_path; bad[2] = "vmmcall"; /* without the dashes it is not the carrier */
        CHECK(hvwire_main(3, bad) == 1 && !stub.seen[0] && !stub.seen[1]);
    }

    CHECK(RemoveVectoredExceptionHandler(handler));
    for (routine = 0; routine < 2; ++routine)
        for (by = 0; by < 2; ++by) CHECK(patch(stub.site[routine][by], by, 0));
    remove(log_path);
    return 0;
}

static int run_bench(const char *log_path, int present, UINT64 steal, const char *mode)
{
    char *argv[] = { "hvbench", "--quick", "--target-ms", "1", (char *)log_path, (char *)mode, 0 };
    FILE *f;
    size_t n;
    int rc;
    memset(timeline, 0, sizeof timeline); memset(&stock_xprof_latch, 0, sizeof stock_xprof_latch);
    if (sim_cpus > 1) STOCK_XPROF_BOARD(timelines, sim_cpus);
    total_askers = 0;
    memset(&stock_wire_stats, 0, sizeof stock_wire_stats);
    memset(&session, 0, sizeof session);
    serial_len = 0; serial[0] = 0; hv_present = present; steal_at = steal; wire_calls = 0;
    if (present) stock_uart("HV:STOCK:RUN\r\n"); /* what a boot prints on entering its run loop, before any receipt */
    last_count_rcx = 0; accepted_receipts = 0;
    g_log = NULL; g_seq = 0; g_requests = 0; g_wire = WIRE_NOHV; g_fail = 0; g_profile = 0; g_reestablished = 0;
    g_stuck = 0;
    remove(log_path);
    bench_log = log_path; retire_after_end = 0;
    lose_counts = 0; rdtscp_under_hv = 0; rdtsc_previous_count = 0;
    tsc_back_total = 0; tsc_frozen = 0; qpc_slow = 0; qpc_slow_base = 0;
    qpc_call_samples = 0; qpc_previous_calls[0] = qpc_previous_calls[1] = 0; qpc_frozen = 0; cpuid_beyond_max = 0;
    for (n = 0; n < sim_cpus; ++n) { /* first guest entries, the second vCPU's 50 ms after the first's */
        if (n) Sleep(50);
        run->last_clock = sim_reference();
        STOCK_XPROF_ENTER(&timeline[n], &run->last_clock);
    }
    rc = hvbench_main(mode ? 6 : 5, argv);
    f = fopen(log_path, "rb");
    if (!f) return -1;
    n = fread(log_text, 1, sizeof log_text - 1, f);
    log_text[n] = 0;
    fclose(f);
    return rc;
}

static const char *line_of(const char *prefix)
{
    return strstr(log_text, prefix);
}
static int field(const char *line, const char *key, UINT64 *value)
{
    char pattern[64];
    const char *at, *end = line ? strchr(line, '\n') : 0;
    snprintf(pattern, sizeof pattern, " %s=", key);
    at = line ? strstr(line, pattern) : 0;
    if (!at || !end || at > end) return 0;
    *value = strtoull(at + strlen(pattern), 0, 0);
    return 1;
}
/* Nonzero when @needle occurs in the one line that starts at @line (up to and including its \n). */
static int in_line(const char *line, const char *needle)
{
    const char *at = line ? strstr(line, needle) : 0, *end = line ? strchr(line, '\n') : 0;
    return at && end && at + strlen(needle) <= end + 1;
}
static unsigned count_of(const char *text, const char *needle)
{
    unsigned n = 0;
    for (text = strstr(text, needle); text; text = strstr(text + 1, needle)) ++n;
    return n;
}
/* A measured clock row of a log with clock_proof=1 ends with its kind and four fault counts, all 0. */
static const char clean_clock_row[] =
    " check_kind=clock clock_backward=0 clock_early=0 clock_late=0 clock_stalled=0\r\n";
/* The check kind every row must print, written here rather than taken from the program's table; "sampled"
 * marks the three sampling clock rows, which must also end clean (clean_clock_row), "rounds" the wake-up
 * row and "state" the isolation row, failed_units rows that also print their own counts. */
static const char *const row_kinds[][2] = {
    { "compute_splitmix", "value" }, { "cpuid_leaf0", "value" }, { "cpuid_leaf1", "value" },
    { "mem_first_touch_4k", "value" }, { "syscall_nt_query_process", "failed_units" },
    { "qpc_read", "sampled" }, { "rdtsc_lfence", "sampled" }, { "rdtscp", "sampled" },
    { "syscall_process_id", "failed_units" }, { "current_processor_number", "value" },
    { "yield_sleep0", "value" }, { "yield_switch_thread", "value" },
    { "context_switch_same_vp", "failed_units" }, { "timer_arm_cancel", "failed_units" },
    { "timer_wake_500us", "failed_units" }, { "timer_wake_5ms", "failed_units" },
    { "tlb_shootdown_protect", "failed_units" }, { "mem_page_touch", "value" },
    { "mem_bandwidth_read_64mib", "value" }, { "mem_bandwidth_read_256mib", "value" },
    { "mem_dense_chase_64mib", "value" }, { "mem_dense_chase_256mib", "value" },
    { "process_spawn", "failed_units" }, { "file_write_unbuffered", "failed_units" },
    { "file_read_unbuffered", "failed_units" }, { "mem_first_touch_large_page", "value" },
    { "hypercall_ping", "failed_units" }, { "idle_sleep", "value" }, { "tsc_cross_lp_monotonic", "clock" },
    { "mem_random_chase", "failed_units" }, { "timer_wait_500us", "failed_units" },
    { "ipi_wake_pingpong", "rounds" }, { "ipi_broadcast_flush", "failed_units" },
    { "tlb_remote_protect", "takes" }, { "tlb_remote_decommit", "failed_units" },
    { "vcpu_state_isolation", "state" } };
/* Checks the current log (log_text, a clean run with clock_proof=1): every one of the table rows is present
 * in row_kinds' order, every row that is not status=unsupported prints the kind row_kinds gives it, and
 * check_kind= appears on those rows only. Run over both arms, so that a row unsupported in one is checked
 * in the other. Returns 0 when all hold, 1 (after printing the failed condition) otherwise. */
static int row_kinds_hold(unsigned table)
{
    char prefix[96], kind[96];
    const char *line;
    unsigned k, checked = 0;
    CHECK(sizeof row_kinds / sizeof row_kinds[0] == table);
    for (k = 0; k < table; ++k) {
        snprintf(prefix, sizeof prefix, "HVBENCH v=1 workload=%s index=%u ", row_kinds[k][0], k);
        line = line_of(prefix);
        CHECK(line);
        if (in_line(line, " status=unsupported ")) continue;
        if (!strcmp(row_kinds[k][1], "sampled")) snprintf(kind, sizeof kind, "%s", clean_clock_row);
        else if (!strcmp(row_kinds[k][1], "rounds")) snprintf(kind, sizeof kind, " check_kind=failed_units round_max_ticks=");
        else if (!strcmp(row_kinds[k][1], "state")) snprintf(kind, sizeof kind, " check_kind=failed_units state_checks=");
        else if (!strcmp(row_kinds[k][1], "takes")) snprintf(kind, sizeof kind, " check_kind=failed_units protect_takes=");
        else snprintf(kind, sizeof kind, " check_kind=%s\r\n", row_kinds[k][1]);
        CHECK(in_line(line, kind));
        ++checked;
    }
    CHECK(checked == table - count_of(log_text, " status=unsupported ") && count_of(log_text, " check_kind=") == checked);
    return 0;
}

/* Accepted slot-32 (exit count) receipts on the simulated serial log. */
static unsigned count_receipts(void)
{
    unsigned n = 0;
    const char *at;
    for (at = strstr(serial, "HV:WIRE:RCX="); at; at = strstr(at + 1, "HV:WIRE:RCX=")) {
        unsigned long long rcx = 0, r10 = 0;
        if (sscanf(at, "HV:WIRE:RCX=%llx:R10=%llx", &rcx, &r10) == 2 && rcx >> 58 == HV_WIRE_SLOT_DIAG &&
            r10 == HV_WIRE_ACCEPTED) ++n;
    }
    return n;
}
static int file_exists(const char *path) { return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; }

/* One register of the state loop's thread is changed while it runs, as a hypervisor that mixes up two
 * processors' registers would. The labels bound the code in which every register but RSP is a pattern. */
extern const UINT8 hvb_state_first[], hvb_state_last[];
static void corrupt(CONTEXT *c, int kind)
{
    if (kind == STATE_GPR) c->R12 ^= 1;
    else if (kind == STATE_SSE) c->Xmm15.Low ^= 1;
    else if (kind == STATE_X87) c->FltSave.FloatRegisters[3].Low ^= 1;
    else c->MxCsr = c->FltSave.MxCsr ^= 0x2000; /* rounding */
}
/* Exceptions the test plants. A breakpoint in place of the state loop's RDTSC or CPUID counts how often the
 * instruction is executed and leaves other values in the registers it writes, as an exit does. A guard page
 * raises one exception at the first access, here that of the helper which has to read it. */
static UINT8 *exit_site[2]; /* the loop's RDTSC and CPUID */
static volatile LONG exit_hits[2], guard_hits;
static LONG CALLBACK planted(EXCEPTION_POINTERS *e)
{
    CONTEXT *c = e->ContextRecord;
    int k;
    if (e->ExceptionRecord->ExceptionCode == STATUS_GUARD_PAGE_VIOLATION &&
        e->ExceptionRecord->ExceptionInformation[1] == (UINT_PTR)g_protect_page) {
        guard_hits += GetCurrentThreadId() != helper_test_thread;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    for (k = 0; k < 2; ++k)
        if (e->ExceptionRecord->ExceptionCode == EXCEPTION_BREAKPOINT && exit_site[k] && c->Rip == (UINT_PTR)exit_site[k]) {
            ++exit_hits[k];
            c->Rax = c->Rdx = 0x5a5a5a5a;
            if (k) c->Rbx = c->Rcx = 0x5a5a5a5a;
            c->Rip += 2;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    return EXCEPTION_CONTINUE_SEARCH;
}

/* work_state's window ends when the threads named have compared and the main thread went round at least twice */
static int second_compared(void) { return tick_reads > 3 && g_state[1].checks; }
static int both_compared(void) { return second_compared() && g_state[0].checks; }
/* work_state runs on two processors and one of its threads has compared nothing yet */
static int state_waits(void)
{
    return !g_state_stop && g_state[1].processor == 1 && !(g_state[0].checks && g_state[1].checks);
}

static int leak_kind;
static volatile LONG leak_stop;
static DWORD WINAPI leak_state(LPVOID victim)
{
    while (!leak_stop) {
        static CONTEXT c;
        int done = 0;
        if (SuspendThread(victim) == (DWORD)-1) return 1;
        c.ContextFlags = CONTEXT_FULL;
        if (GetThreadContext(victim, &c) && c.Rip >= (UINT_PTR)hvb_state_first && c.Rip < (UINT_PTR)hvb_state_last) {
            corrupt(&c, leak_kind);
            done = SetThreadContext(victim, &c);
        }
        ResumeThread(victim);
        if (done) return 0;
        SwitchToThread();
    }
    return 1;
}

/* Optional argument: a directory that receives the simulated logs, so the
 * result parser can be run on the real program's output:
 *   build\hvbench_wire_test.exe build\sim
 *   set HVBENCH_SIM_DIR=build\sim & python -m unittest test_hvbench_results
 * They hold this workstation's clocks and CPUID: keep them out of the
 * repository (the committed tests use invented records instead). */
static int save(const char *dir, const char *name, const char *text)
{
    static const char banner[] =
        "# SYNTHETIC: written by lab/tests/hvbench_wire_test.c (simulated exits on a workstation); not a measurement\n";
    char path[512];
    FILE *f;
    if (!dir) return 1;
    snprintf(path, sizeof path, "%s\\%s", dir, name);
    f = fopen(path, "wb");
    if (!f) return 0;
    fputs(banner, f); fputs(text, f);
    return fclose(f) == 0;
}

/* Ordinal of a wire request in a profile run, counted from the establish (1). A window read
 * is 1 LATCH + 3 per row + STOCK_XPROF_META_COUNT requests, so the ordinals follow the layout:
 * establish, count, MARK probe, __at_start__ read (1 row), then per workload MARK, read, NOTE. */
enum {
    REQ_FIRST_NOTE = 3 + (1 + 3 + STOCK_XPROF_META_COUNT) + 1 + (1 + STOCK_XPROF_META_COUNT) + 1, /* compute_splitmix: no rows */
    REQ_CPUID0_MARK = REQ_FIRST_NOTE + 1,
    REQ_CPUID1_MARK = REQ_CPUID0_MARK + 1 + (1 + 3 + STOCK_XPROF_META_COUNT) + 1,
    REQ_CPUID1_META_READ = REQ_CPUID1_MARK + 1 + 1 + 3 + 2 /* third meta READ of that window */
};

int main(int argc, char **argv)
{
    const char *log_path = "build\\hvbench_wire_test.log", *line, *fixtures = argc > 1 ? argv[1] : 0;
    UINT64 units, count, total, sum, rows, cycles, v, host, guest, ser, fast_count, fast_cycles, elapsed, pings;
    const unsigned table = (unsigned)(sizeof workloads / sizeof workloads[0]); /* rows of the benchmark */
    unsigned unsupported_rows, measured;
    char end_line[96], temp_file[MAX_PATH + 24], *slash;
    DWORD_PTR process_mask = 0, system_mask = 0, second;
    int two_processors;

    if (argc == 2 && !strcmp(argv[1], "--spawn-child")) return hvbench_main(argc, argv);
    if (argc == 2 && !strcmp(argv[1], "--fail-child")) return 3;
    if (argc == 2 && !strcmp(argv[1], "--slow-child")) { Sleep(10000); return 0; }
    main_thread = helper_test_thread = GetCurrentThreadId();
    InitializeCriticalSection(&board_lock);
    /* two processors of this process's mask, where it has them, for the whole test */
    CHECK(GetProcessAffinityMask(GetCurrentProcess(), &process_mask, &system_mask) && process_mask);
    second = process_mask & (process_mask - 1);
    second &= 0 - second;
    process_mask = (process_mask & (0 - process_mask)) | second;
    CHECK(SetProcessAffinityMask(GetCurrentProcess(), process_mask));
    two_processors = second != 0;
    release_peer = CreateEventW(NULL, TRUE, FALSE, NULL);
    peer_held = CreateEventW(NULL, TRUE, FALSE, NULL);
    CHECK(release_peer && peer_held);
    CHECK(carrier_cases(log_path) == 0);
    CHECK(g_timeout_ms == 5000); /* the program's own bound, before the test takes another */
    g_timeout_ms = ALIVE_MS;
    /* beside a busy process each yield gives a whole time slice away, and the 64 units these rows start with
     * take a second; the table's calibration finds the count from one unit as well */
    for (v = 0, count = 0; v < table; ++v)
        if (workloads[v].run == work_sleep0 || workloads[v].run == work_switch_thread) {
            CHECK(workloads[v].min_units == 64);
            workloads[v].min_units = 1; ++count;
        }
    CHECK(count == 2);
    CHECK(setup_spawn() == SETUP_OK);
    CHECK(spawn_children(1, L"--fail-child", 30000) == 1);
    CHECK(spawn_children(1, L"--slow-child", 50) == 1);
    {   /* Read back the thread's mask after an actual affinity change, not just the saved copy. */
        DWORD_PTR old, restored;
        old = SetThreadAffinityMask(GetCurrentThread(), process_mask);
        CHECK(old && setup_switch() == SETUP_OK);
        teardown_switch();
        restored = SetThreadAffinityMask(GetCurrentThread(), old);
        CHECK(restored == process_mask);
    }
    {   /* The row may not silently use a different timer from the header. */
        HANDLE timer = timer_create(&g_timer_high);
        CHECK(timer); CloseHandle(timer);
        g_timer_high = !g_timer_high;
        CHECK(setup_timer() == SETUP_FAILED && !g_timer);
    }
    CHECK(GetModuleFileNameA(NULL, temp_file, MAX_PATH) && (slash = strrchr(temp_file, '\\')) != NULL);
    strcpy(slash + 1, "hvbench-file.tmp");
    {   /* A pre-existing file is neither scratch space nor ours to remove, even on setup failure. */
        HANDLE sentinel = CreateFileA(temp_file, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD n;
        char data[4];
        CHECK(sentinel != INVALID_HANDLE_VALUE);
        CHECK(WriteFile(sentinel, "keep", 4, &n, NULL) && n == 4);
        CHECK(setup_file() == SETUP_FAILED);
        CloseHandle(sentinel);
        CHECK(setup_file() == SETUP_FAILED);
        file_close();
        sentinel = CreateFileA(temp_file, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(sentinel != INVALID_HANDLE_VALUE && ReadFile(sentinel, data, 4, &n, NULL) && n == 4);
        CHECK(!memcmp(data, "keep", 4));
        CloseHandle(sentinel);
        CHECK(DeleteFileA(temp_file));
    }
    CHECK(setup_protect() == SETUP_OK);
    CHECK(!work_protect(64) && protects == 64 && protects_readonly == 32);
    teardown_protect();
    refuse_affinity = 1;
    CHECK(setup_switch() == SETUP_FAILED && failed_peer && WaitForSingleObject(failed_peer, 0) == WAIT_OBJECT_0);
    CloseHandle(failed_peer);
    refuse_affinity = 0;
    {   /* One page succeeds, the next calibration step cannot allocate two. */
        Workload large = { "mem_first_touch_large_page", "page", 0, work_touch_large,
                           prepare_large, cleanup_mem, 1, 2, 0, 0, CHECK_VALUE, 0 };
        g_log = tmpfile();
        CHECK(g_log);
        limit_large = 1; g_large_page = 4096; g_qpc_hz = 10000000;
        CHECK(measure(&large, 0, 10000, 1) && !g_fail);
        rewind(g_log);
        CHECK(fgets(log_text, sizeof log_text, g_log) && strstr(log_text, "status=unsupported reason=large_pages_error_8"));
        fclose(g_log); g_log = NULL; limit_large = 0;
    }

    {   /* tsc_cross_lp_monotonic: two processors start a pinned peer that stops cleanly; a process
         * that may use one processor reports the row unsupported for that reason */
        if (two_processors) {
            /* the helper is bound to every other processor of the mask in turn, the first one as well */
            DWORD_PTR others = process_mask & (process_mask - 1);
            sim_cpus = 2;
            g_fail = 0; helper_masks = 0;
            CHECK(setup_cross() == SETUP_OK && g_cross_thread);
            CHECK(work_cross(2u * g_cross.other_count) == 0);
            teardown_cross();
            CHECK(!g_cross_thread && !g_fail && helper_masks == others);
            /* the helper's affinity cannot be set: setup fails and the suspended helper is resumed, so it
             * returns before its handle is closed */
            refuse_affinity = 1;
            CHECK(setup_cross() == SETUP_FAILED && !g_cross_thread && failed_peer &&
                  WaitForSingleObject(failed_peer, 0) == WAIT_OBJECT_0);
            CloseHandle(failed_peer); failed_peer = NULL;
            refuse_affinity = 0;
            /* the helper does not hand the token back within the timeout: one fault, and the row stops */
            cross_stall = 1; g_fail = 0;
            CHECK(setup_cross() == SETUP_OK);
            jump_when(is_held);
            CHECK(work_cross(4) == 1 && g_cross.timed_out && !time_jump);
            SetEvent(release_peer);
            teardown_cross();
            CHECK(!g_cross_thread && !g_fail && !cross_stall && hold_over());
            {   /* one that does not end either: the program does not wait for it any longer */
                HANDLE peer;
                cross_stall = 1;
                CHECK(setup_cross() == SETUP_OK);
                jump_when(is_held);
                CHECK(work_cross(4) == 1 && !time_jump);
                peer = g_cross_thread;
                g_timeout_ms = 50; /* the peer is held: it cannot end in time */
                teardown_cross();
                g_timeout_ms = ALIVE_MS;
                SetEvent(release_peer);
                CHECK(g_stuck && g_fail && WaitForSingleObject(peer, ALIVE_MS) == WAIT_OBJECT_0 && hold_over());
                CloseHandle(peer);
                SetThreadAffinityMask(GetCurrentThread(), g_cross_old_mask);
                g_cross_thread = NULL; g_cross_old_mask = 0; g_stuck = g_fail = 0;
            }
        }
        sim_cpus = 1;
        CHECK(setup_cross() == SETUP_UNSUPPORTED && !strcmp(g_reason, "one_processor") && !g_cross_thread);
    }
    {   /* the state loop gives back what it was given, for odd and even block counts and many values */
        HvbState in, out;
        UINT64 wrong[STATE_KINDS] = { 0 };
        unsigned i;
        int kind;
        for (i = 0; i < 64; ++i) {
            state_fill(&in, 0, i); in.blocks = 1u + i % 3u;
            memset(&out, 0, sizeof out);
            hvb_state_loop(&in, &out);
            state_compare(&in, &out, wrong);
        }
        for (i = 0; i < STATE_KINDS; ++i) CHECK(!wrong[i]);
        /* two processors never hold the same value in a register, or a mix-up of the two would not show */
        state_fill(&in, 0, 7); state_fill(&out, 1, 7);
        state_compare(&in, &out, wrong);
        CHECK(wrong[STATE_GPR] == 15 && wrong[STATE_SSE] == 16 && wrong[STATE_X87] == 8);
        {   /* the loop makes its own exits: with 5 blocks to go RDTSC, CPUID, RDTSC, CPUID, RDTSC, and what they
             * write does not reach the values */
            void *handler = AddVectoredExceptionHandler(1, planted);
            UINT8 *at;
            DWORD old, unused;
            for (at = (UINT8 *)hvb_state_first; at + 1 < hvb_state_last; ++at)
                if (at[0] == 0x0f && (at[1] == 0x31 || at[1] == 0xa2)) exit_site[at[1] == 0xa2] = at;
            CHECK(handler && exit_site[0] && exit_site[1]);
            CHECK(VirtualProtect((void *)hvb_state_first, hvb_state_last - hvb_state_first, PAGE_EXECUTE_READWRITE, &old));
            *exit_site[0] = *exit_site[1] = 0xcc;
            FlushInstructionCache(GetCurrentProcess(), hvb_state_first, hvb_state_last - hvb_state_first);
            state_fill(&in, 0, 8); in.blocks = 5;
            memset(wrong, 0, sizeof wrong);
            hvb_state_loop(&in, &out);
            *exit_site[0] = *exit_site[1] = 0x0f;
            FlushInstructionCache(GetCurrentProcess(), hvb_state_first, hvb_state_last - hvb_state_first);
            CHECK(VirtualProtect((void *)hvb_state_first, hvb_state_last - hvb_state_first, old, &unused));
            exit_site[0] = exit_site[1] = NULL;
            RemoveVectoredExceptionHandler(handler);
            state_compare(&in, &out, wrong);
            CHECK(exit_hits[0] == 3 && exit_hits[1] == 2);
            for (i = 0; i < STATE_KINDS; ++i) CHECK(!wrong[i]);
        }
        /* one register changed in mid-loop is one register wrong at the end, of its own kind and no other */
        for (kind = STATE_GPR; kind <= STATE_CONTROL; ++kind) {
            HANDLE self, leak;
            DWORD code = 1;
            ULONGLONG start = GetTickCount64();
            CHECK(DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self, 0, FALSE,
                                  DUPLICATE_SAME_ACCESS));
            state_fill(&in, 0, 1000u + (unsigned)kind); in.blocks = 256;
            memset(wrong, 0, sizeof wrong);
            leak_kind = kind;
            leak = CreateThread(NULL, 0, leak_state, self, 0, NULL);
            CHECK(leak);
            do { /* the loop runs until the other thread has met it; it changes one register once */
                hvb_state_loop(&in, &out);
                state_compare(&in, &out, wrong);
            } while (WaitForSingleObject(leak, 0) == WAIT_TIMEOUT && GetTickCount64() - start < ALIVE_MS);
            InterlockedExchange(&leak_stop, 1);
            CHECK(WaitForSingleObject(leak, ALIVE_MS) == WAIT_OBJECT_0 && GetExitCodeThread(leak, &code) && !code);
            leak_stop = 0;
            CloseHandle(leak); CloseHandle(self);
            for (i = 0; i < STATE_KINDS; ++i) CHECK(wrong[i] == ((int)i == kind));
        }
    }
    {   /* the rows that need a second processor */
        sim_cpus = 1;
        CHECK(setup_wake() == SETUP_UNSUPPORTED && !strcmp(g_reason, "one_processor") && !g_switch_thread);
        CHECK(setup_remote() == SETUP_UNSUPPORTED && !strcmp(g_reason, "one_processor") && !g_remote.count);
        CHECK(setup_state() == SETUP_UNSUPPORTED && !strcmp(g_reason, "one_processor"));
        if (two_processors) {
            sim_cpus = 2; g_fail = 0;
            /* the woken thread is on the other processor */
            helper_masks = 0;
            CHECK(setup_wake() == SETUP_OK && helper_masks == second && main_mask == (process_mask & ~second) &&
                  work_switch(8) == 0);
            teardown_switch();
            CHECK(!g_switch_thread && !g_fail);
            /* a round whose helper does not answer in time is a failed unit, in either loop */
            stuck_peer = 1; g_timeout_ms = 50;
            CHECK(setup_wake() == SETUP_OK && work_switch(1) == 1 && is_held() && work_wake(1) == 1 && !endless_rounds);
            SetEvent(release_peer);
            g_timeout_ms = ALIVE_MS;
            teardown_switch();
            CHECK(!g_switch_thread && !g_stuck && g_fail && hold_over()); /* the helper's own exit code */
            g_fail = 0;
            {   /* late wake-ups among many are counted, whatever they do to the batch; calibration's are not. The
                 * guest's QPC moves in three rounds only, so a loaded machine makes no other round late. */
                Workload wake = { "ipi_wake_pingpong", "roundtrip", 1, work_wake, 0, 0, 256, 256, setup_wake, teardown_switch,
                                  CHECK_FAILED_UNITS, 0 };
                UINT64 late, longest;
                LARGE_INTEGER hz;
                QueryPerformanceFrequency(&hz);
                g_qpc_hz = (UINT64)hz.QuadPart;
                g_log = tmpfile();
                CHECK(g_log);
                late_round = 100; g_rounds.late = 1000;
                qpc_manual_at = real_qpc(); qpc_manual = 1;
                CHECK(measure(&wake, 31, 1, 1) && !g_fail && !late_round);
                qpc_manual = 0;
                rewind(g_log);
                CHECK(fgets(log_text, sizeof log_text, g_log) && field(log_text, "rounds_late", &late) && late == 2 &&
                      field(log_text, "round_max_ns", &longest) && longest > 14000000 && strstr(log_text, " errors=0 ") &&
                      strstr(log_text, " round_bound_ns=1000000 ") && strstr(log_text, " round_result=late\n"));
                fclose(g_log); g_log = NULL;
                /* a helper that answered every round and then does not end: its times are no result */
                g_log = tmpfile();
                CHECK(g_log);
                stuck_at_end = 1; g_timeout_ms = 50;
                CHECK(!measure(&wake, 31, 1, 1) && g_stuck && g_fail && g_switch_thread);
                CHECK(WaitForSingleObject(peer_held, ALIVE_MS) == WAIT_OBJECT_0 && !stuck_at_end);
                rewind(g_log);
                CHECK(fgets(log_text, sizeof log_text, g_log) && !strcmp(log_text,
                      "HVBENCH v=1 workload=ipi_wake_pingpong index=31 unit=roundtrip status=skipped reason=helper_stuck\n"));
                fclose(g_log); g_log = NULL;
                SetEvent(release_peer);
                g_stuck = g_fail = 0; g_timeout_ms = ALIVE_MS;
                teardown_switch();
                CHECK(!g_switch_thread && !g_stuck && !g_fail && hold_over());
            }
            /* so is the thread that reads the page; one that stops running fails the batch */
            helper_masks = 0;
            CHECK(setup_remote() == SETUP_OK && g_remote.count == 1 && helper_masks == second &&
                  main_mask == (process_mask & ~second));
            /* each row does its work: a flush per unit, a written page per decommit */
            flushes = protects = decommits_written = 0;
            CHECK(work_broadcast(8) == 0 && flushes == 8 && !protects);
            CHECK(work_remote_decommit(8) == 0 && decommits_written == 8 && flushes == 8 && !protects);
            {   /* the helper reads the page */
                void *handler = AddVectoredExceptionHandler(1, planted);
                UINT64 start = GetTickCount64();
                DWORD old;
                CHECK(handler && VirtualProtect((void *)g_protect_page, 4096, PAGE_READWRITE | PAGE_GUARD, &old));
                while (!guard_hits && GetTickCount64() - start < ALIVE_MS) Sleep(1);
                RemoveVectoredExceptionHandler(handler);
                CHECK(guard_hits == 1);
            }
            CHECK(freeze(g_remote.thread[0]));
            jump_when(second_read);
            CHECK(work_broadcast(8) == 1 && !time_jump);
            jump_when(second_read);
            CHECK(work_remote_decommit(8) == 1 && !time_jump);
            {   /* a helper that does not end keeps its page and does not keep the program */
                HANDLE reader = g_remote.thread[0];
                CHECK(SuspendThread(reader) == 1);
                g_timeout_ms = 50;
                teardown_remote();
                CHECK(g_stuck && g_fail && g_protect_page && *g_protect_page == 1);
                CHECK(ResumeThread(reader) == 1);
                g_stuck = g_fail = 0; g_timeout_ms = ALIVE_MS;
                teardown_remote();
            }
            CHECK(setup_remote() == SETUP_OK && work_broadcast(8) == 0);
            teardown_remote();
            CHECK(!g_remote.count && !g_protect_page && !g_decommit);
            /* tlb_remote_protect: both rights in turn, and every taking stops the helper, which writes on the
             * other processor, by a fault of its own */
            helper_masks = 0; protects = protects_readonly = 0;
            CHECK(setup_remote_protect() == SETUP_OK && g_remote.count == 1 && helper_masks == second &&
                  main_mask == (process_mask & ~second));
            CHECK(work_remote_protect(200) == 0 && protects == 200 && protects_readonly == 100 && g_protect.takes == 100 &&
                  g_protect.faults == 100 && g_remote.helper[0].faults == 100 && *protect_line(0) > 100);
            /* a helper on this thread's processor faults as well, but nobody had to be reached */
            CHECK(SetThreadAffinityMask(g_remote.thread[0], process_mask & ~second) == second);
            CHECK(work_remote_protect(4) == 2 && g_protect.same_processor == 2 && !g_protect.unseen && !g_protect.timed_out);
            CHECK(SetThreadAffinityMask(g_remote.thread[0], second) && work_remote_protect(4) == 0);
            /* a right that is not taken: the helper writes on and never faults. The row stops at the first */
            silent_protect = 1;
            CHECK(work_remote_protect(8) == 2 && g_protect.unseen == 1 && g_protect.late_writes == 1 && g_protect.timed_out);
            silent_protect = 0;
            teardown_remote();
            /* a helper that stands still is not proof either, and the next setup starts afresh */
            CHECK(setup_remote_protect() == SETUP_OK && !g_protect.timed_out && work_remote_protect(4) == 0);
            CHECK(freeze(g_remote.thread[0]));
            jump_when(second_read);
            CHECK(work_remote_protect(8) == 1 && g_protect.unseen == 1 && !g_protect.late_writes && g_protect.timed_out);
            CHECK(ResumeThread(g_remote.thread[0]) == 1);
            teardown_remote();
            CHECK(!g_remote.count && !g_protect_page && !g_stuck && !g_fail);
            {   /* the row line of a right that is not taken names the reason and is no result */
                Workload row = { "tlb_remote_protect", "protect", 1, work_remote_protect, 0, 0, 64, 64, setup_remote_protect,
                                 teardown_remote, CHECK_FAILED_UNITS, 0 };
                g_log = tmpfile();
                CHECK(g_log);
                silent_protect = 1;
                CHECK(!measure(&row, 33, 1, 1) && g_fail && !g_stuck);
                silent_protect = 0; g_fail = 0;
                rewind(g_log);
                CHECK(fgets(log_text, sizeof log_text, g_log) && !strcmp(log_text,
                      "HVBENCH v=1 workload=tlb_remote_protect index=33 unit=protect status=skipped reason=helper_not_reached\n"));
                fclose(g_log); g_log = NULL;
            }
            CHECK(commit_decommit(1) == 1); /* no region: the page is committed elsewhere, its decommit fails */
            refuse_affinity = 1;
            CHECK(setup_remote() == SETUP_FAILED && !g_remote.count && failed_peer &&
                  WaitForSingleObject(failed_peer, 0) == WAIT_OBJECT_0);
            CloseHandle(failed_peer); failed_peer = NULL;
            refuse_affinity = 0;
            /* both processors compare, each with a thread of its own; with no time to compare anything the row fails */
            helper_masks = 0; cpuid_loops = rdtsc_loops = protects_readonly = 0;
            jump_when(both_compared);
            CHECK(work_state(ALIVE_MS) == 0 && g_state[0].checks && g_state[1].checks && !g_state[0].processor &&
                  g_state[1].processor == 1);
            CHECK(cpuid_loops && rdtsc_loops && protects_readonly); /* the main thread's exits and page changes */
            {
                DWORD_PTR both[MAX_PROCESSORS];
                CHECK(processor_list(both) == 2 && helper_masks == (both[0] | both[1]));
            }
            hold_helper = 1; g_timeout_ms = 50; /* the first thread never runs: it is not waited for without end */
            jump_when(second_compared);
            CHECK(work_state(ALIVE_MS) == 1 && g_state_wrong[STATE_IDLE] == 1 && g_stuck && g_fail);
            CHECK(ResumeThread(failed_peer) == 1 && WaitForSingleObject(failed_peer, ALIVE_MS) == WAIT_OBJECT_0);
            CloseHandle(failed_peer); failed_peer = NULL;
            g_stuck = g_fail = 0; g_timeout_ms = ALIVE_MS;
            refuse_affinity = 1;
            CHECK(work_state(50) >= 1 && g_state_wrong[STATE_IDLE] >= 1);
            CloseHandle(failed_peer); failed_peer = NULL;
            refuse_affinity = 0;
            sim_cpus = 1;
        }
    }
    {   /* stall rule: a clock C that went from 1000 to 1100 (at least 99 ticks) while the other clock O went
         * from 0 to 10000 (at most 10001 ticks) has at most 101.02 O ticks per C tick. A batch is long enough
         * to require C to advance when its O span, less one O tick, holds two C ticks: 204 O ticks, not 203.
         * One C tick of batch (equal first and last C samples are then normal) is never enough. */
        ClockChain c = { 1000, 1100, 0, 1 }, o = { 0, 10000, 0, 1 }, never = { 1000, 1000, 0, 1 };
        CHECK(lasted_two_ticks(&c, 1100, &o, 10000, 10000, 10204) && !lasted_two_ticks(&c, 1100, &o, 10000, 10000, 10203));
        CHECK(!lasted_two_ticks(&c, 1100, &o, 10000, 10000, 10102));
        CHECK(!lasted_two_ticks(&never, 1000, &o, 10000, 10000, 1000000)); /* C never advanced: no rate, no claim */
    }
    {   /* reference rule at QPC 10 MHz (one tick = one reference unit), reference span 1000, brackets 5 and 8:
         * the guest span may be 2 short (one tick + one unit) and 17 long (brackets + 3 ticks + 1 unit), the
         * slack the bound allowed, 16 ticks and one unit = 1700 ns */
        UINT64 span;
        double slack = 0;
        g_qpc_hz = 10000000;
        for (span = 990; span <= 1030; ++span)
            CHECK(reference_bound(span, 5, 8, 1000, &slack) == (span < 998 ? REF_SLOW : span > 1017 ? REF_FAST : REF_OK));
        CHECK(slack == 1700.0);
    }
    {   /* the chase rows' successor table is one cycle through every node: a walk returns to its
         * start after exactly as many loads as there are nodes, and not before */
        static UINT8 nodes[1024 * 64];
        UINT64 at = 0, steps = 0;
        chase_build(nodes, 1024);
        do { at = *(UINT64 *)(nodes + (at << 6)); ++steps; } while (at && steps <= 1024);
        CHECK(steps == 1024);
    }

    {   /* mem_random_chase: one node per 4 KiB page, at line (page mod 64), all in ONE cycle: a walk returns
         * to its start after exactly RANDOM_NODES loads and not before */
        static UINT8 seen[RANDOM_NODES];
        static UINT32 first_order[RANDOM_NODES];
        const UINT8 *start, *at;
        UINT8 *node;
        UINT64 steps = 0;
        unsigned i, near_pages = 0;
        CHECK(setup_random_chase() == SETUP_OK);
        /* every page of the 256 MiB buffer but the last, and in random order: with a random order about 32
         * successors lie within 16 pages of their predecessor, in address order all of them do */
        CHECK(g_buf_bytes == 256ull * MIB && ((UINT64)RANDOM_NODES + 1) << 12 == g_buf_bytes);
        for (i = 1; i < RANDOM_NODES; ++i)
            near_pages += g_random_order[i] - g_random_order[i - 1] + 16u <= 32u;
        CHECK(near_pages < 256);
        memcpy(first_order, g_random_order, sizeof first_order);
        at = start = random_node(g_random_order[0]);
        do {
            UINT64 offset = (UINT64)(at - g_buf), page = offset >> 12;
            CHECK(offset < g_buf_bytes && page < RANDOM_NODES && (offset & 4095u) == (page & 63u) << 6 && !seen[page]);
            seen[page] = 1;
            at = *(const UINT8 *const *)at;
            ++steps;
        } while (at != start && steps <= RANDOM_NODES);
        CHECK(steps == RANDOM_NODES);
        /* consecutive batches, one of them longer than the cycle, end where their load counts lead */
        CHECK(work_random_chase(4096) == 0 && work_random_chase(70000) == 0 && work_random_chase(4096) == 0);
        /* one node on the path skips its successor: the batch ends one node further, all its loads fail */
        node = random_node(g_random_order[g_random_step]);
        *(UINT8 **)node = **(UINT8 ***)node;
        CHECK(work_random_chase(4096) == 4096);
        /* the same over exactly one cycle: a walk that left out whole cycles would end where it should */
        CHECK(work_random_chase(RANDOM_NODES) == RANDOM_NODES);
        teardown_random_chase();
        /* every run visits the pages in the same order: a second set-up repeats it, and its ends are those a
         * separate calculation gives for the row's fixed seed, so a seed that differs between runs fails */
        CHECK(setup_random_chase() == SETUP_OK && !memcmp(first_order, g_random_order, sizeof first_order));
        CHECK(first_order[0] == 38765 && first_order[1] == 23118 && first_order[2] == 6379 &&
              first_order[RANDOM_NODES - 1] == 37689);
        teardown_random_chase();
        CHECK(!g_random_order && !g_buf);
    }
    {   /* the two new rows as the table has them, through measure(), with one batch of fixed size: a clean
         * row, then the fault, counted in check and errors, and the run fails */
        Workload chase = workloads[29], timed = workloads[30];
        /* 16 waits ask for 8 ms; the rule allows 1 ms less: 70,000 ticks of 100 ns pass, one less fails */
        static const struct { int manual; LONGLONG ticks; int fails; } waits[] = {
            { 0, 0, 0 }, { 1, 70000, 0 }, { 1, 69999, 1 } };
        LARGE_INTEGER hz;
        Batch one;
        UINT8 *node;
        unsigned broken, i;
        CHECK(!strcmp(chase.name, "mem_random_chase") && chase.setup == setup_random_chase);
        /* the batch bounds the README states */
        CHECK(!strcmp(timed.name, "timer_wait_500us") && timed.min_units == 8 && timed.max_units == 256);
        chase.setup = 0; /* below, so that a node can be broken before the row runs */
        chase.min_units = chase.max_units = 4096;
        timed.min_units = timed.max_units = 16;
        QueryPerformanceFrequency(&hz);
        g_qpc_hz = (UINT64)hz.QuadPart;
        for (broken = 0; broken <= 1; ++broken) {
            g_log = tmpfile(); g_fail = 0;
            CHECK(g_log && setup_random_chase() == SETUP_OK);
            if (broken) {
                node = random_node(g_random_order[g_random_step]);
                *(UINT8 **)node = **(UINT8 ***)node;
            }
            CHECK(measure(&chase, 29, 1, 1) && g_fail == (int)broken);
            rewind(g_log);
            CHECK(fgets(log_text, sizeof log_text, g_log) &&
                  strstr(log_text, broken ? " check=0x1000 errors=4096 " : " check=0x0 errors=0 "));
            fclose(g_log);
            CHECK(!g_random_order && !g_buf);
        }
        /* first with Windows' own wait and clock, then with waits that all succeed and a batch of a set
         * length. Each run of the row asks for 1 ms resolution once, releases it once and makes 16 waits */
        for (i = 0; i < 3; ++i) {
            g_log = tmpfile(); g_fail = 0;
            CHECK(g_log);
            delay_calls = delay_other = period_begins = period_ends = period_other = 0;
            qpc_manual = waits[i].manual; qpc_manual_at = 1; delay_ticks = waits[i].ticks;
            if (qpc_manual) g_qpc_hz = 10000000;
            CHECK(measure(&timed, 30, 1, 1) && g_fail == waits[i].fails);
            qpc_manual = 0;
            CHECK(delay_calls == 16 && !delay_other && period_begins == 1 && period_ends == 1 && !period_other);
            rewind(g_log);
            CHECK(fgets(log_text, sizeof log_text, g_log) &&
                  strstr(log_text, waits[i].fails ? " check=0x10 errors=16 " : " check=0x0 errors=0 "));
            fclose(g_log);
        }
        /* a refused resolution request is a failed setup, with nothing to release */
        period_refused = 1;
        CHECK(setup_timer_wait() == SETUP_FAILED && period_begins == 1 && period_ends == 1);
        period_refused = 0;
        /* single batches of the table's own entry: the floor follows the waits of the batch, not the row's
         * minimum, and a failed wait stays counted in a batch that lasted long enough */
        CHECK(setup_timer_wait() == SETUP_OK);
        qpc_manual = 1;
        delay_ticks = 69999;
        CHECK(run_batch(&workloads[30], 16, &one) && one.check == 16);
        delay_ticks = 1000000; delay_fail = 1;
        CHECK(run_batch(&workloads[30], 16, &one) && one.check == 1);
        qpc_manual = 0;
        teardown_timer_wait();
        /* a call that does not return STATUS_SUCCESS is a failed wait (GetCurrentThreadId is never 0) */
        g_nt_delay = (NtDelayExecutionFn)(void *)GetCurrentThreadId;
        CHECK(work_timer_wait_500us(3) == 3);
        g_nt_delay = NULL; g_log = NULL; g_fail = 0;
    }

    /* ---- hypervisor arm ---- */
    CHECK(run_bench(log_path, 1, 0, 0) == 0);
    CHECK(save(fixtures, "hvbench-sim-hv.txt", log_text) && save(fixtures, "hvbench-sim-serial.txt", serial));
    CHECK(line_of("HVBENCH_RUN v=1 arm=hv wire=accepted profile=on "));
    /* every row of the table is accounted for: measured, or unsupported with a reason. RDTSCP is
     * not in the virtual CPU, so that row is never executed there; large pages depend on this
     * workstation's account, so that row is either */
    unsupported_rows = count_of(log_text, " status=unsupported reason=");
    measured = table - unsupported_rows;
    CHECK(line_of("HVBENCH v=1 workload=rdtscp index=7 unit=op ratio=1 status=unsupported "
                  "reason=cpuid_80000001_edx27_clear\r\n") && rdtscp_under_hv == 0);
    CHECK(unsupported_rows == 1u + (line_of("workload=mem_first_touch_large_page index=25 unit=page ratio=0 "
                                            "status=unsupported reason=") != NULL) + 6u);
    CHECK(!strstr(log_text, "status=skipped") && count_of(log_text, " errors=0 ") == measured);
    /* every row was named before it started */
    CHECK(count_of(log_text, "HVBENCH_ROW v=1 workload=") == table);
    /* every measured row says what its check value is, as row_kinds says it must */
    CHECK(row_kinds_hold(table) == 0 && count_of(log_text, " check_kind=") == measured);
    CHECK(in_line(line_of("HVBENCH v=1 workload=rdtsc_lfence "), " check=0x0 errors=0 "));
    /* the board of this arm has one vCPU: the cross-processor row says so, and the profile is layout 2 */
    CHECK(line_of("HVBENCH v=1 workload=tsc_cross_lp_monotonic index=28 unit=roundtrip ratio=1 status=unsupported "
                  "reason=one_processor\r\n") && in_line(line_of("HVBENCH_RUN v=1 "), " cpus=1 "));
    CHECK(!strstr(log_text, " vcpus=") && !strstr(log_text, "HVBENCH_XVCPU") && !strstr(serial, ":VCPUS=") && !strstr(serial, ":V=0000000000000000\r\n"));
    /* clock proof: the marker, a harness chain without a backward read, every delta window's guest
     * clocks agree with the hypervisor's reference clock */
    /* the hypervisor's highest extended leaf is 8000_0008h: the program does not read 8000_0021h there and
     * says so; Fn8000_0007_EDX of its virtual CPU is 0 */
    CHECK(in_line(line_of("HVBENCH_RUN v=1 "), " clock_proof=1 lfence_serializing=unknown tsc_invariant=0\r\n") &&
          cpuid_beyond_max == 0);
    line = line_of("HVBENCH_END v=1 ");
    CHECK(field(line, "clock_reads", &v) && v >= 4u * 3u * measured + 8u * measured + 18u &&
          in_line(line, " qpc_backward=0 tsc_backward=0\r\n"));
    CHECK(field(line, "run_tsc_cycles", &cycles) && field(line, "run_tsc_outer", &v) && v >= cycles);
    CHECK(count_of(log_text, " ref_check=ok ") == measured && !strstr(log_text, " ref_check=slow") &&
          !strstr(log_text, " ref_check=fast") && count_of(log_text, " ref_slack_ns=") == measured);
    /* the whole run against the reference, from the LATCH_TOTAL of __at_start__ to that of __at_end__ */
    line = line_of("HVBENCH_XPROF v=1 workload=__at_end__ window=total status=ok ");
    CHECK(in_line(line, " run_ref_check=ok ") && field(line, "run_guest_qpc_span", &v) &&
          field(line, "run_guest_qpc_start", &count) && field(line, "run_guest_qpc_end", &total) &&
          v > count + total && count && total && in_line(line, " run_ref_slack_frac="));
    CHECK(!in_line(line_of("HVBENCH_XPROF v=1 workload=__at_start__ window=total status=ok "), " run_"));
    line = line_of("HVBENCH_XPROF v=1 workload=cpuid_leaf0 window=delta ");
    CHECK(field(line, "guest_qpc_span", &v) && field(line, "guest_qpc_mark", &count) &&
          field(line, "guest_qpc_latch", &total) && v > count + total &&
          field(line, "guest_tsc_span", &host) && field(line, "guest_tsc_inner", &guest) && host > guest);
    CHECK(!file_exists(temp_file)); /* the file rows removed their file */
    snprintf(end_line, sizeof end_line, "HVBENCH_END v=1 result=PASS arm=hv profile=on workloads=%u ", table);
    CHECK(line_of(end_line));
    line = line_of("HVBENCH_RUN v=1 ");
    CHECK(field(line, "rows", &v) && v == table && strstr(line, " rev=unknown ") && strstr(line, " windows=") &&
          field(line, "mem_mb", &v) && v);
    CHECK(strstr(line, g_timer_high ? " timer=high_resolution clock_proof=1 " : " timer=clock_tick clock_proof=1 "));
    /* the serial end marker (retire) is not sent before the complete log is in the file */
    CHECK(retire_after_end && accepted_receipts == wire_calls);
    line = line_of("HVBENCH_END v=1 ");
    CHECK(field(line, "wire_requests", &v) && v == wire_calls); /* counts the retire that follows the line */
    /* the slot-32 exit counter at start and end brackets the run */
    line = line_of("HVBENCH_RUN v=1 ");
    CHECK(field(line, "hv_exits_start", &v) && v == 2); /* establish + this count */
    line = line_of("HVBENCH_END v=1 ");
    CHECK(field(line, "hv_exits_end", &v) && v == stock_wire_stats.exits - 1); /* the retire came after it */
    CHECK(count_of(log_text, "\nHVBENCH v=1 workload=") == table + 1); /* the table + wire_xprof_read */
    CHECK(count_of(log_text, "HVBENCH_XPROF v=1 ") == measured + 2);   /* at_start, one delta per measured row, at_end */
    CHECK(count_of(log_text, " status=ok ") == measured + 2 && count_of(log_text, " sum=ok ") == measured + 2 &&
          count_of(log_text, " tiling=ok ") == measured + 2 && !strstr(log_text, "MISMATCH"));
    /* hypercall_ping: every request is one CPUID exit in its window and one accepted slot-32
     * receipt; calibration requests are outside the window and are in calib_units */
    line = line_of("HVBENCH v=1 workload=hypercall_ping index=26 unit=request ratio=0 ");
    CHECK(field(line, "units", &units) && units && field(line, "calib_units", &pings) && pings);
    pings += units;
    CHECK(count_receipts() == pings + 2); /* + the first and the final count */
    line = line_of("HVBENCH_XEXIT v=1 workload=hypercall_ping window=delta exitcode=0x72 ");
    CHECK(field(line, "count", &count) && count == units);
    /* cpuid window: exactly the timed CPUIDs, the two wire requests excluded */
    line = line_of("HVBENCH v=1 workload=cpuid_leaf0 ");
    CHECK(field(line, "units", &units) && units >= 3 * 16);
    line = line_of("HVBENCH_XEXIT v=1 workload=cpuid_leaf0 window=delta exitcode=0x72 ");
    CHECK(field(line, "count", &count) && count == units && field(line, "cycles", &cycles) && cycles);
    line = line_of("HVBENCH_XPROF v=1 workload=cpuid_leaf0 window=delta ");
    CHECK(field(line, "total_exits", &total) && field(line, "sum_counts", &sum) && field(line, "rows", &rows));
    CHECK(total == units && sum == units && rows == 1);
    CHECK(field(line, "host_cycles", &v) && v == cycles);
    /* the hypervisor retires no exit below its run loop: the two fast fields are still on the
     * line, both zero, and the window tiles without them */
    CHECK(field(line, "fast_count", &fast_count) && fast_count == 0);
    CHECK(field(line, "host_cycles", &host) && field(line, "guest_cycles", &guest) &&
          field(line, "serial_cycles", &ser) && field(line, "fast_cycles", &fast_cycles) &&
          field(line, "tsc_elapsed", &elapsed));
    CHECK(fast_cycles == 0 && host + guest + ser == elapsed);
    {   /* serial receipt of the guest's own line: M = index:8 | units:56, V = QPC ticks */
        char expect[80];
        line = line_of("HVBENCH v=1 workload=cpuid_leaf0 index=1 ");
        CHECK(field(line, "qpc_ticks", &v));
        snprintf(expect, sizeof expect, "HV:XPROF:NOTE:M=%016llX:V=%016llX\r\n", (1ull << 56) | units, v);
        CHECK(strstr(serial, expect));
    }
    /* rdtsc window: its own EXITCODE */
    line = line_of("HVBENCH v=1 workload=rdtsc_lfence ");
    CHECK(field(line, "units", &units) && units);
    line = line_of("HVBENCH_XEXIT v=1 workload=rdtsc_lfence window=delta exitcode=0x6e ");
    CHECK(field(line, "count", &count) && count == units);
    CHECK(!line_of("HVBENCH_XEXIT v=1 workload=rdtsc_lfence window=delta exitcode=0x72 "));
    /* a workload without exits has an empty window */
    line = line_of("HVBENCH_XPROF v=1 workload=compute_splitmix window=delta ");
    CHECK(field(line, "total_exits", &total) && total == 0 && field(line, "rows", &rows) && rows == 0);
    CHECK(!line_of("HVBENCH_XEXIT v=1 workload=compute_splitmix "));
    /* serial side: one NOTE per measured workload, one final dump whose SUM equals TOTAL */
    CHECK(count_of(serial, "HV:XPROF:NOTE:M=") == measured);
    CHECK(count_of(serial, "HV:XPROF:BEGIN:") == 1 && strstr(serial, ":MARK=0048564245454E44:"));
    line = strstr(serial, "HV:XPROF:BEGIN:");
    CHECK(sscanf(strstr(line, ":TOTAL="), ":TOTAL=%llx:SUM=%llx", &total, &sum) == 2 && total == sum && total);
    CHECK(strstr(serial, "HV:XPROF:K=000000000000006E:N=") && strstr(serial, "HV:XPROF:K=0000000000000072:N="));
    CHECK(strstr(serial, "HV:XPROF:OVF:N=0000000000000000:") && strstr(serial, "HV:XPROF:END:ROWS=0000000000000002\r\n"));
    /* the whole-run table keeps its fast row, empty, and tiles without it */
    {
        UINT64 at_end = 1;
        CHECK(sscanf(strstr(line, ":HOST="), ":HOST=%llx:GUEST=%llx:SERIAL=%llx:TSC=%llx", &host, &guest, &ser, &elapsed) == 4);
        CHECK(strstr(serial, "HV:XPROF:FAST:N=0000000000000000:C=0000000000000000\r\n"));
        CHECK(host + guest + ser == elapsed);
        CHECK(field(line_of("HVBENCH_XPROF v=1 workload=__at_end__ window=total "), "fast_count", &at_end) && at_end == 0);
    }
    CHECK(!session.valid); /* retired */

    /* ---- one sample the simulated rdtsc_lfence loop computes falls below its predecessor inside a timed
     *      batch: that row counts one clock fault in check and in errors, and the run is a FAIL although
     *      every call succeeded ---- */
    tsc_back_in_batch = 1;
    CHECK(run_bench(log_path, 1, 0, 0) == 1);
    CHECK(!tsc_back_in_batch);
    CHECK(save(fixtures, "hvbench-sim-hv-tsc-back.txt", log_text) &&
          save(fixtures, "hvbench-sim-serial-tsc-back.txt", serial));
    line = line_of("HVBENCH v=1 workload=rdtsc_lfence ");
    CHECK(in_line(line, " check=0x1 errors=1 ") &&
          in_line(line, " check_kind=clock clock_backward=1 clock_early=0 clock_late=0 clock_stalled=0\r\n"));
    CHECK(count_of(log_text, " errors=0 ") == measured - 1 && !strstr(log_text, "status=skipped"));
    CHECK(in_line(line_of("HVBENCH_END v=1 "), " qpc_backward=0 tsc_backward=0\r\n")); /* the harness reads agree */
    snprintf(end_line, sizeof end_line, "HVBENCH_END v=1 result=FAIL arm=hv profile=on workloads=%u ", table);
    CHECK(line_of(end_line));

    /* ---- the same in the row's first calibration call: the timed batches are clean (check=0x0), the
     *      calibration fault is in errors, and the run is a FAIL ---- */
    tsc_back_in_calibration = 1;
    CHECK(run_bench(log_path, 1, 0, 0) == 1);
    CHECK(!tsc_back_in_calibration);
    CHECK(save(fixtures, "hvbench-sim-hv-tsc-calibration.txt", log_text) &&
          save(fixtures, "hvbench-sim-serial-tsc-calibration.txt", serial));
    line = line_of("HVBENCH v=1 workload=rdtsc_lfence ");
    CHECK(in_line(line, " check=0x0 errors=1 ") && in_line(line, clean_clock_row));
    CHECK(count_of(log_text, " errors=0 ") == measured - 1 && line_of(end_line));
    CHECK(in_line(line_of("HVBENCH_END v=1 "), " qpc_backward=0 tsc_backward=0\r\n"));

    /* ---- the guest TSC is set back between two batches (at compute_splitmix's NOTE): no clock row
     *      sees it, the harness chain does, and the run is a FAIL ---- */
    tsc_back_at = REQ_FIRST_NOTE;
    CHECK(run_bench(log_path, 1, 0, 0) == 1);
    tsc_back_at = 0;
    CHECK(save(fixtures, "hvbench-sim-hv-tsc-boundary.txt", log_text) &&
          save(fixtures, "hvbench-sim-serial-tsc-boundary.txt", serial));
    CHECK(in_line(line_of("HVBENCH_END v=1 result=FAIL "), " qpc_backward=0 tsc_backward=1\r\n"));
    CHECK(count_of(log_text, " errors=0 ") == measured && count_of(log_text, " ref_check=ok ") == measured);

    /* ---- the guest TSC steps back just before (1) or just after (2) the samples of one timed
     *      rdtsc_lfence batch: no sample is below its predecessor and no harness read below the
     *      previous one, but the first sample lies below the read before the loop (clock_early), or
     *      the last above the read after it (clock_late) ---- */
    for (v = 1; v <= 2; ++v) {
        tsc_edge = (int)v;
        CHECK(run_bench(log_path, 1, 0, 0) == 1);
        CHECK(!tsc_edge);
        CHECK(save(fixtures, v == 1 ? "hvbench-sim-hv-tsc-early.txt" : "hvbench-sim-hv-tsc-late.txt", log_text) &&
              save(fixtures, v == 1 ? "hvbench-sim-serial-tsc-early.txt" : "hvbench-sim-serial-tsc-late.txt", serial));
        line = line_of("HVBENCH v=1 workload=rdtsc_lfence ");
        CHECK(in_line(line, " check=0x1 errors=1 ") &&
              in_line(line, v == 1 ? " clock_backward=0 clock_early=1 clock_late=0 clock_stalled=0\r\n"
                                   : " clock_backward=0 clock_early=0 clock_late=1 clock_stalled=0\r\n"));
        CHECK(in_line(line_of("HVBENCH_END v=1 result=FAIL "), " qpc_backward=0 tsc_backward=0\r\n"));
    }

    /* ---- the guest TSC stops at the first rdtsc_lfence batch: no sample is lower than another and
     *      no harness read is lower than the previous one, but every batch of that row is stalled ---- */
    tsc_freeze = 1;
    CHECK(run_bench(log_path, 1, 0, 0) == 1);
    tsc_freeze = 0;
    CHECK(save(fixtures, "hvbench-sim-hv-tsc-stall.txt", log_text) &&
          save(fixtures, "hvbench-sim-serial-tsc-stall.txt", serial));
    line = line_of("HVBENCH v=1 workload=rdtsc_lfence ");
    CHECK(in_line(line, " check=0x3 ") && field(line, "errors", &v) && v > 3 &&
          in_line(line, " clock_backward=0 clock_early=0 clock_late=0 clock_stalled=3\r\n"));
    CHECK(in_line(line_of("HVBENCH_END v=1 result=FAIL "), " qpc_backward=0 tsc_backward=0\r\n"));

    /* ---- the QPC steps back once inside a timed batch of qpc_read's loop (1), or stands still for one
     *      such batch while the harness reads around it run (2): that row counts the clock fault ---- */
    for (v = 1; v <= 2; ++v) {
        if (v == 1) qpc_back_in_batch = 1; else qpc_freeze_in_batch = 1;
        CHECK(run_bench(log_path, 1, 0, 0) == 1);
        CHECK(!qpc_back_in_batch && !qpc_freeze_in_batch);
        CHECK(save(fixtures, v == 1 ? "hvbench-sim-hv-qpc-back.txt" : "hvbench-sim-hv-qpc-stall.txt", log_text) &&
              save(fixtures, v == 1 ? "hvbench-sim-serial-qpc-back.txt" : "hvbench-sim-serial-qpc-stall.txt", serial));
        line = line_of("HVBENCH v=1 workload=qpc_read ");
        CHECK(in_line(line, " check=0x1 errors=1 ") &&
              in_line(line, v == 1 ? " clock_backward=1 clock_early=0 clock_late=0 clock_stalled=0\r\n"
                                   : " clock_backward=0 clock_early=0 clock_late=0 clock_stalled=1\r\n"));
        CHECK(in_line(line_of("HVBENCH_END v=1 result=FAIL "), " qpc_backward=0 tsc_backward=0\r\n"));
    }

    /* ---- the guest's QPC runs 3 % slower than the hypervisor's reference clock from cpuid_leaf0's
     *      MARK until after its LATCH_DELTA: that window, and only that one, is slow ---- */
    slow_qpc_from = REQ_CPUID0_MARK; slow_qpc_to = REQ_CPUID0_MARK + 2;
    CHECK(run_bench(log_path, 1, 0, 0) == 1);
    slow_qpc_from = slow_qpc_to = 0;
    CHECK(save(fixtures, "hvbench-sim-hv-qpc-slow.txt", log_text) &&
          save(fixtures, "hvbench-sim-serial-qpc-slow.txt", serial));
    CHECK(in_line(line_of("HVBENCH_XPROF v=1 workload=cpuid_leaf0 window=delta status=ok "), " ref_check=slow "));
    CHECK(count_of(log_text, " ref_check=ok ") == measured - 1 && line_of("HVBENCH_END v=1 result=FAIL "));
    CHECK(count_of(log_text, " errors=0 ") == measured);

    /* ---- the cross-processor peer reads a TSC 10^9 ticks behind the benchmark's thread (1), or the
     *      benchmark's thread one behind the peer (2), or the peer reads a QPC 10^7 ticks behind (3): every
     *      handover to the lagging thread is a violation, counted in that clock row, whichever thread and
     *      whichever clock sees it ---- */
    if (two_processors) {
        const unsigned rows2 = table - 1u - (line_of("workload=mem_first_touch_large_page index=25 unit=page ratio=0 "
                                                     "status=unsupported reason=") != NULL); /* all but rdtscp */
        DWORD_PTR here;
        sim_cpus = 2;
        time_hold = state_waits; /* the 300 ms of the state row do not end before both threads have compared */
        /* ---- a board with two vCPUs, no fault: the profile is layout 4, every window adds up over the vCPUs,
         *      and the program, which starts on the second processor, asks for both whole-run windows on the
         *      first: their reference spans begin at the first entry of the vCPU that asks ---- */
        here = SetThreadAffinityMask(GetCurrentThread(), second);
        CHECK(here && run_bench(log_path, 1, 0, 0) == 0);
        CHECK(SetThreadAffinityMask(GetCurrentThread(), here) == second && total_askers == 1);
        CHECK(save(fixtures, "hvbench-sim-hv-smp.txt", log_text) && save(fixtures, "hvbench-sim-serial-smp.txt", serial));
        CHECK(line_of("HVBENCH_RUN v=1 arm=hv wire=accepted profile=on ") &&
              in_line(line_of("HVBENCH_RUN v=1 "), " cpus=2 "));
        CHECK(row_kinds_hold(table) == 0 && count_of(log_text, " errors=0 ") == rows2);
        line = line_of("HVBENCH v=1 workload=tsc_cross_lp_monotonic index=28 unit=roundtrip ratio=1 ");
        CHECK(in_line(line, " check=0x0 errors=0 ") && in_line(line, " check_kind=clock\r\n"));
        line = line_of("HVBENCH v=1 workload=tlb_remote_protect index=33 unit=protect ratio=1 ");
        CHECK(field(line, "units", &units) && field(line, "protect_takes", &v) && v == units / 2 &&
              field(line, "protect_faults", &v) && v == units / 2 && in_line(line, " protect_helpers=1 ") &&
              in_line(line, " protect_failed=0 protect_unseen=0 protect_late_writes=0 protect_same_processor=0\r\n"));
        line = line_of("HVBENCH v=1 workload=vcpu_state_isolation index=35 unit=ms ratio=0 batches=1 ");
        CHECK(field(line, "units", &units) && units == 300 && field(line, "state_checks", &v) && v >= 2 &&
              in_line(line, " state_gpr=0 state_sse=0 state_x87=0 state_control=0 state_idle=0\r\n"));
        CHECK(count_of(log_text, " vcpus=2 ") == rows2 + 2 && count_of(log_text, " tiling=ok ") == rows2 + 2 &&
              count_of(log_text, " sum=ok ") == rows2 + 2 && count_of(log_text, " ref_check=ok ") == rows2 &&
              count_of(log_text, "HVBENCH_XVCPU v=1 ") == 2 * (rows2 + 2) && strstr(log_text, " run_ref_check=ok "));
        for (line = line_of("HVBENCH_XPROF v=1 "); line; line = strstr(line + 1, "HVBENCH_XPROF v=1 ")) {
            const char *share = strstr(line, "HVBENCH_XVCPU v=1 "), *other = share ? strstr(share + 1, "HVBENCH_XVCPU v=1 ") : 0;
            static const char *const names[][2] = { { "sum_counts", "exits" }, { "host_cycles", "host_cycles" },
                { "guest_cycles", "guest_cycles" }, { "lock_cycles", "lock_cycles" }, { "elapsed_sum", "tsc_elapsed" } };
            CHECK(in_line(share, " vcpu=0 ") && in_line(other, " vcpu=1 "));
            for (count = 0; count < sizeof names / sizeof names[0]; ++count)
                CHECK(field(line, names[count][0], &total) && field(share, names[count][1], &v) &&
                      field(other, names[count][1], &sum) && v + sum == total);
        }
        /* the end table is layout 4's; both vCPUs made requests */
        CHECK(strstr(serial, "HV:XPROF:BEGIN:V=0000000000000004:MARK=0048564245454E44:") &&
              strstr(serial, ":VCPUS=0000000000000002:LOCK=") && !strstr(serial, "HV:XPROF:VCPU:"));
        CHECK(strstr(serial, ":V=0000000000000000\r\n") && strstr(serial, ":V=0000000000000001\r\n"));
        CHECK(retire_after_end && accepted_receipts == wire_calls);
        /* the timing pass of that board */
        CHECK(run_bench(log_path, 1, 0, "--no-profile") == 0);
        CHECK(save(fixtures, "hvbench-sim-hv-smp-timing.txt", log_text) &&
              save(fixtures, "hvbench-sim-serial-smp-timing.txt", serial));

        for (cross_skew = 1; cross_skew <= 3; ++cross_skew) {
            CHECK(run_bench(log_path, 1, 0, 0) == 1);
            if (cross_skew != 2)
                CHECK(save(fixtures, cross_skew == 1 ? "hvbench-sim-hv-cross.txt" : "hvbench-sim-hv-cross-qpc.txt", log_text) &&
                      save(fixtures, cross_skew == 1 ? "hvbench-sim-serial-cross.txt" : "hvbench-sim-serial-cross-qpc.txt",
                           serial));
            line = line_of("HVBENCH v=1 workload=tsc_cross_lp_monotonic ");
            /* one reception per roundtrip is the lagging thread's: one violation per timed roundtrip */
            CHECK(field(line, "units", &units) && field(line, "check", &v) && v == units &&
                  field(line, "errors", &count) && count > v && in_line(line, " check_kind=clock\r\n"));
            CHECK(count_of(log_text, " errors=0 ") == rows2 - 1 && line_of("HVBENCH_END v=1 result=FAIL "));
        }
        cross_skew = 0;
        time_hold = NULL;
        sim_cpus = 1;
    } else puts("hvbench wire arm: one processor, no case of a board with two vCPUs");
    snprintf(end_line, sizeof end_line, "HVBENCH_END v=1 result=PASS arm=hv profile=on workloads=%u ", table);

    /* ---- the helper of context_switch_same_vp is never heard of again: the row fails by name, no further row
     *      starts, and the run still ends with its END line and the retire a watcher waits for ---- */
    stuck_peer = 1; g_timeout_ms = 50; /* no row before that one waits for a thread */
    CHECK(run_bench(log_path, 1, 0, "--no-profile") == 1);
    SetEvent(release_peer);
    g_timeout_ms = ALIVE_MS;
    CHECK(save(fixtures, "hvbench-sim-hv-stuck.txt", log_text) && save(fixtures, "hvbench-sim-serial-stuck.txt", serial));
    CHECK(!stuck_peer && line_of("HVBENCH_ROW v=1 workload=context_switch_same_vp index=12\r\n"
        "HVBENCH v=1 workload=context_switch_same_vp index=12 unit=roundtrip status=skipped reason=helper_stuck\r\n"
        "HVBENCH_END v=1 result=FAIL arm=hv profile=off workloads=12 ") && retire_after_end);
    g_switch_thread = g_switch_here = g_switch_peer = NULL; g_switch_old_mask = 0;
    CHECK(SetThreadAffinityMask(GetCurrentThread(), process_mask));

    /* ---- the single session is replaced between two windows (at the first NOTE):
     *      one re-establish, one retry, run complete ---- */
    CHECK(run_bench(log_path, 1, REQ_FIRST_NOTE, 0) == 0);
    CHECK(line_of(end_line));
    CHECK(count_of(log_text, " status=ok ") == measured + 2 && count_of(log_text, " sum=ok ") == measured + 2);
    CHECK(stock_wire_stats.session_gen == 2 && g_reestablished == 1);

    /* ---- replaced inside a window (at a READ of the cpuid_leaf1 window): that window
     *      may hold another client's exits or latch, so it is not reported as ok and the run fails ---- */
    CHECK(run_bench(log_path, 1, REQ_CPUID1_META_READ, 0) == 1);
    CHECK(line_of("HVBENCH_XPROF v=1 workload=cpuid_leaf1 window=delta status=session_replaced "));
    CHECK(count_of(log_text, " status=ok ") == measured + 1 && count_of(log_text, "status=session_replaced") == 1);
    snprintf(end_line, sizeof end_line, "HVBENCH_END v=1 result=FAIL arm=hv profile=on workloads=%u ", table);
    CHECK(line_of(end_line));

    /* ---- slot 33 starts refusing after the run began: failed windows are FAIL, never a silent PASS ---- */
    refuse_from = REQ_CPUID0_MARK;
    CHECK(run_bench(log_path, 1, 0, 0) == 1);
    refuse_from = 0;
    CHECK(count_of(log_text, "status=mark_failed") == measured - 1 &&
          line_of("workload=__at_end__ window=total status=rejected "));
    CHECK(line_of(end_line));
    CHECK(count_of(log_text, "\nHVBENCH v=1 workload=") == table + 1); /* the timing lines are still all there */

    /* ---- timing pass under the hypervisor: no slot-33 request, no profile output, own end marker ---- */
    CHECK(run_bench(log_path, 1, 0, "--no-profile") == 0);
    CHECK(save(fixtures, "hvbench-sim-hv-timing.txt", log_text) && save(fixtures, "hvbench-sim-serial-timing.txt", serial));
    CHECK(line_of("HVBENCH_RUN v=1 arm=hv wire=accepted profile=off "));
    /* establish, count, the pings, count, retire: the final count's sequence number is 2 + pings */
    line = line_of("HVBENCH v=1 workload=hypercall_ping ");
    CHECK(field(line, "units", &units) && field(line, "calib_units", &pings));
    pings += units;
    snprintf(end_line, sizeof end_line, "HVBENCH_END v=1 result=PASS arm=hv profile=off workloads=%u wire_requests=%llu ",
             table, pings + 4);
    CHECK(line_of(end_line));
    CHECK(count_of(log_text, "\nHVBENCH v=1 workload=") == table && !strstr(log_text, "HVBENCH_X"));
    CHECK(!strstr(serial, "HV:XPROF") && count_of(serial, "HV:WIRE:RCX=") == pings + 4);
    CHECK(!timeline[0].marked && !stock_xprof_latch.latched && !stock_xprof_latch.serial_request);
    CHECK(accepted_receipts == pings + 4 && last_count_rcx == stock_wire_pack(HV_WIRE_SLOT_DIAG, (UINT32)pings + 2, 0) &&
          !session.valid);
    CHECK(retire_after_end);

    /* ---- the guest QPC loses 5 % of one timed cpuid_leaf0 batch while the TSC runs: no check of the
     *      program sees it (no clock row, no window in this pass), so the run passes; the result tools
     *      refuse the row (its QPC span is shorter than its TSC span allows) ---- */
    qpc_lag_in_batch = 1; cpuid_previous_count = 0;
    CHECK(run_bench(log_path, 1, 0, "--no-profile") == 0);
    CHECK(!qpc_lag_in_batch && line_of("HVBENCH_END v=1 result=PASS arm=hv profile=off "));
    CHECK(save(fixtures, "hvbench-sim-hv-qpc-lag.txt", log_text) &&
          save(fixtures, "hvbench-sim-serial-qpc-lag.txt", serial));

    /* ---- 200 ms between the run's first QPC read and its inner TSC read: the outer TSC span holds
     *      them, the inner one does not; the result tools accept the run (they bound the clocks'
     *      ratio with the outer span) ---- */
    run_gap_ms = 200;
    CHECK(run_bench(log_path, 1, 0, "--no-profile") == 0);
    line = line_of("HVBENCH_END v=1 result=PASS arm=hv profile=off ");
    CHECK(!run_gap_ms && field(line, "run_tsc_cycles", &cycles) && field(line, "run_tsc_outer", &v) &&
          field(line, "tsc_hz_est", &host) && v - cycles > host / 10); /* at least 100 ms of TSC between them */
    CHECK(save(fixtures, "hvbench-sim-hv-run-gap.txt", log_text) &&
          save(fixtures, "hvbench-sim-serial-run-gap.txt", serial));

    /* ---- one ping is refused twice (the request and its retry): that row reports the failed
     *      unit and the run is a FAIL, not a row with a smaller count ---- */
    lose_count_at = 5; /* establish, count, two pings, then this one */
    CHECK(run_bench(log_path, 1, 0, "--no-profile") == 1);
    lose_count_at = 0;
    line = line_of("HVBENCH v=1 workload=hypercall_ping ");
    CHECK(field(line, "errors", &v) && v == 1 && count_of(log_text, " errors=0 ") == measured - 1);
    snprintf(end_line, sizeof end_line, "HVBENCH_END v=1 result=FAIL arm=hv profile=off workloads=%u ", table);
    CHECK(line_of(end_line));

    {   /* One failed timed unit, no calibration. Its check must also count as an error. */
        Workload ping = { "hypercall_ping", "request", 0, work_ping, 0, 0, 1, 1, 0, 0, CHECK_FAILED_UNITS, 1 };
        g_log = tmpfile(); g_fail = 0;
        CHECK(g_log && wire_establish() == WIRE_OK);
        lose_count_at = wire_calls + 1;
        CHECK(measure(&ping, 0, 1, 1) && g_fail);
        rewind(g_log);
        CHECK(fgets(log_text, sizeof log_text, g_log) && strstr(log_text, "errors=1 calib_units=0"));
        fclose(g_log); g_log = NULL; lose_count_at = 0;
    }
    /* ---- slot 33 refused (profile compiled out below): falls back to a timing pass, same end marker ---- */
    slot33_refused = 1;
    CHECK(run_bench(log_path, 1, 0, 0) == 0);
    slot33_refused = 0;
    CHECK(save(fixtures, "hvbench-sim-hv-unavailable.txt", log_text) &&
          save(fixtures, "hvbench-sim-serial-unavailable.txt", serial));
    CHECK(line_of("HVBENCH_RUN v=1 arm=hv wire=accepted profile=unavailable "));
    line = line_of("HVBENCH v=1 workload=hypercall_ping ");
    CHECK(field(line, "units", &units) && field(line, "calib_units", &pings));
    pings += units;
    snprintf(end_line, sizeof end_line,
             "HVBENCH_END v=1 result=PASS arm=hv profile=unavailable workloads=%u wire_requests=%llu ", table, pings + 5);
    CHECK(line_of(end_line));
    CHECK(count_of(log_text, "\nHVBENCH v=1 workload=") == table && !strstr(log_text, "HVBENCH_X") &&
          !strstr(serial, "HV:XPROF"));
    CHECK(accepted_receipts == pings + 4 && last_count_rcx == stock_wire_pack(HV_WIRE_SLOT_DIAG, (UINT32)pings + 2, 0) &&
          stock_wire_stats.session_gen == 1);

    /* ---- a log that cannot be opened: FAIL before the first wire request, so no end marker
     *      can appear on the serial port for a run whose log does not exist ---- */
    {
        char *bad[] = { "hvbench", "--quick", "build\\hvbench-no-such-directory\\run.log", 0 };
        wire_calls = 0; serial_len = 0; serial[0] = 0; hv_present = 1; g_log = NULL;
        CHECK(hvbench_main(3, bad) == 1 && wire_calls == 0 && serial_len == 0);
    }

    /* ---- a write error on the log in mid-run, even if the last flush succeeds: FAIL and no
     *      retire, so the serial log never shows a completed run whose guest log has a hole ---- */
    spoil_log_at = REQ_FIRST_NOTE;
    CHECK(run_bench(log_path, 1, 0, 0) == 1);
    spoil_log_at = 0;
    CHECK(!retire_after_end && session.valid && !strstr(serial, "HV:WIRE:RCX=3000000000000001:"));
    CHECK(strstr(serial, "HV:XPROF:END:ROWS=")); /* the run itself got as far as its end dump */

    /* ---- no hypervisor: same workload lines, no profile lines ---- */
    sim_cpus = two_processors ? 2 : 1;
    CHECK(run_bench(log_path, 0, 0, 0) == 0);
    CHECK(save(fixtures, "hvbench-sim-nohv.txt", log_text));
    CHECK(line_of("HVBENCH_RUN v=1 arm=nohv wire=nohv profile=off "));
    snprintf(end_line, sizeof end_line, "HVBENCH_END v=1 result=PASS arm=nohv profile=off workloads=%u ", table);
    CHECK(line_of(end_line));
    CHECK(count_of(log_text, "\nHVBENCH v=1 workload=") == table && !strstr(log_text, "HVBENCH_X") && serial_len == 0);
    /* the kinds again, now for the rows the hypervisor arm leaves unsupported: rdtscp where this
     * workstation offers RDTSCP (its kind and its four fault counts are asserted only here) */
    CHECK(row_kinds_hold(table) == 0);
    /* the three sampling clock rows (RDTSCP where this workstation offers it) without a fault, a
     * clean harness chain, no window and so no reference comparison */
    CHECK(count_of(log_text, clean_clock_row) == 2u + !line_of("workload=rdtscp index=7 unit=op ratio=1 status="));
    /* without the hypervisor each CPUID leaf is read where this host lists it (Fn8000_0000 EAX at or
     * above it) and is "unknown" where it does not */
    {
        int host_max[4];
        __cpuid(host_max, (int)0x80000000u);
        line = line_of("HVBENCH_RUN v=1 ");
        CHECK(in_line(line, " lfence_serializing=") && in_line(line, " tsc_invariant=") &&
              in_line(line, " lfence_serializing=unknown") == ((unsigned)host_max[0] < 0x80000021u) &&
              in_line(line, " tsc_invariant=unknown") == ((unsigned)host_max[0] < 0x80000007u) &&
              !strstr(log_text, " run_ref_check="));
    }
    CHECK(in_line(line_of("HVBENCH_END v=1 "), " qpc_backward=0 tsc_backward=0\r\n") && !strstr(log_text, "ref_check="));
    /* the wire row has no counterpart without the hypervisor: reported, not failed, not skipped */
    CHECK(line_of("HVBENCH v=1 workload=hypercall_ping index=26 unit=request ratio=0 status=unsupported "
                  "reason=no_hypervisor\r\n") && !strstr(log_text, "status=skipped"));
    CHECK(!file_exists(temp_file));
    CHECK(in_line(line_of("HVBENCH_RUN v=1 "), " wire_by=cpuid "));

    /* ---- --vmmcall: every request of the run is carried by VMMCALL, in both arms; without a
     *      hypervisor the real routine's #UD is the arm without it ---- */
    sim_by_vmmcall[0] = sim_by_vmmcall[1] = 0;
    CHECK(run_bench(log_path, 1, 0, "--vmmcall") == 0);
    CHECK(line_of("HVBENCH_RUN v=1 arm=hv wire=accepted profile=on ") &&
          in_line(line_of("HVBENCH_RUN v=1 "), " wire_by=vmmcall "));
    CHECK(!sim_by_vmmcall[0] && sim_by_vmmcall[1] == wire_calls && wire_calls && accepted_receipts == wire_calls);
    sim_by_vmmcall[0] = sim_by_vmmcall[1] = 0;
    CHECK(run_bench(log_path, 0, 0, "--vmmcall") == 0);
    CHECK(line_of("HVBENCH_RUN v=1 arm=nohv wire=nohv profile=off ") &&
          in_line(line_of("HVBENCH_RUN v=1 "), " wire_by=vmmcall "));
    CHECK(line_of(end_line) && serial_len == 0 && !sim_by_vmmcall[0] && sim_by_vmmcall[1] == 1);

    /* ---- --only the row that writes the file and leaves it for the read row: the program still
     *      removes it before it ends ---- */
    {
        char *only[] = { "hvbench", "--quick", "--only", "file_write_unbuffered", (char *)log_path, 0 };
        hv_present = 0; g_log = NULL; g_fail = 0; g_wire = WIRE_NOHV; g_profile = 0; g_requests = 0;
        CHECK(hvbench_main(5, only) == 0 && !file_exists(temp_file));
    }
    remove(log_path);
    puts("hvbench wire arm: PASS");
    return 0;
}
