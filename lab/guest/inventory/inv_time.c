/** @file
 * What things cost, as a program can measure it. These lines are kept apart from the facts and are never compared as equal.
 *
 * Every action is measured with two clocks, one after the other: the time-stamp counter, and a thread on another
 * processor that only counts. A hypervisor can shift the first for the program; the second keeps counting while the
 * program's processor is outside the guest. A line is
 *
 *     time cost.<action>=n:<samples>:tsc:<min>,<median>,<p99>:batch:<k>:count:<min>,<median>,<p99>
 *
 * A `tsc` sample is one action, a `count` sample is k of them: the count arrives in steps that are longer than one short
 * instruction. The values contain the cost of reading the clocks and of the loop, which `cost.nothing` shows. `count` is
 * `none` with one processor.
 * On a machine that is itself a virtual machine the numbers say nothing about bare metal.
 */
#include "inventory.h"

#include <intrin.h>
#include <string.h>

/** FreshStep: Windows may fill the neighbours of a page in the same fault, so each first touch is 64 KiB further. */
enum { Samples = 2000, Batch = 64, FarPages = 65536, Page = 4096, FreshStep = 65536 };

static __declspec(align(64)) volatile LONG64 count;
static __declspec(align(64)) volatile LONG stop;
static __declspec(align(64)) volatile LONG64 turn, stamp;

static DWORD WINAPI count_thread(void *cpu)
{
    inv_pin((unsigned)(UINT_PTR)cpu);
    while (!stop) ++count;
    return 0;
}

static int by_value(const void *a, const void *b)
{
    const UINT64 x = *(const UINT64 *)a, y = *(const UINT64 *)b;
    return x < y ? -1 : x > y;
}

typedef LONG(NTAPI *TimerResolution)(ULONG *, ULONG *, ULONG *);
static TimerResolution timer_resolution;
static BYTE *far_page, *new_page;
static const void *vmmcall, *ud2;

/** The actions. @p n counts the calls, so that each can touch a page of its own. */
static void nothing(unsigned n) { (void)n; }
static void do_cpuid(unsigned n) { int r[4]; (void)n; __cpuid(r, 0); }
static void do_rdtsc(unsigned n) { (void)n; __rdtsc(); }
static void do_rdtscp(unsigned n) { unsigned aux; (void)n; __rdtscp(&aux); }
static void do_vmmcall(unsigned n) { InvRegs r = {0}; (void)n; inv_try(vmmcall, &r); }
static void do_ud2(unsigned n) { InvRegs r = {0}; (void)n; inv_try(ud2, &r); }
/** Each time another page, far enough from the last ones that no TLB holds its translation. */
static void far_write(unsigned n) { far_page[(size_t)(n * 40503u % FarPages) * Page + n % 64 * 64]++; }
static void system_call(unsigned n) { ULONG a, b, c; (void)n; timer_resolution(&a, &b, &c); }
static void switch_thread(unsigned n) { (void)n; SwitchToThread(); }
/** The first touch of a page: Windows takes a page fault and fills the page with zeros. */
static void page_fault(unsigned n) { new_page[(size_t)n * FreshStep] = 1; }
/** Interrupts the other processors on which this process runs, here the counting one. */
static void interrupt_others(unsigned n) { (void)n; FlushProcessWriteBuffers(); }

static void costs(int counting)
{
    static const struct {
        const char *name;
        void (*run)(unsigned);
        unsigned batch;
    } actions[] = {{"nothing", nothing, Batch}, {"cpuid", do_cpuid, Batch}, {"rdtsc", do_rdtsc, Batch}, {"rdtscp", do_rdtscp, Batch},
                   {"vmmcall", do_vmmcall, 1}, {"ud2", do_ud2, 1}, {"far-write", far_write, Batch}, {"system-call", system_call, Batch},
                   {"switch-to-thread", switch_thread, Batch}, {"page-fault", page_fault, 1}, {"interrupt-others", interrupt_others, 1}};
    static UINT64 ticks[Samples], counts[Samples];
    for (unsigned a = 0; a < _countof(actions); ++a) {
        char key[40], against[96] = "none";
        unsigned calls = 0;
        for (unsigned n = 0; n < Samples; ++n) {
            unsigned aux;
            _mm_lfence();
            const UINT64 t = __rdtscp(&aux);
            _mm_lfence();
            actions[a].run(calls++);
            ticks[n] = __rdtscp(&aux) - t;
        }
        for (unsigned n = 0; counting && n < Samples; ++n) {
            const LONG64 c = count;
            _mm_lfence();
            for (unsigned k = 0; k < actions[a].batch; ++k) actions[a].run(calls++);
            _mm_lfence();
            counts[n] = (UINT64)(count - c);
        }
        qsort(ticks, Samples, sizeof *ticks, by_value);
        qsort(counts, Samples, sizeof *counts, by_value);
        if (counting)
            snprintf(against, sizeof against, "%llu,%llu,%llu", counts[0], counts[Samples / 2], counts[Samples * 99 / 100]);
        snprintf(key, sizeof key, "cost.%s", actions[a].name);
        inv_line("time", key, "n:%u:tsc:%llu,%llu,%llu:batch:%u:count:%s", (unsigned)Samples, ticks[0], ticks[Samples / 2],
                 ticks[Samples * 99 / 100], actions[a].batch, against);
    }
}

/** Answers with its own time-stamp counter whenever the first processor asks. */
static DWORD WINAPI stamp_thread(void *cpu)
{
    LONG64 want = 1;
    inv_pin((unsigned)(UINT_PTR)cpu);
    while (!stop) {
        if (turn != want) continue;
        stamp = (LONG64)__rdtsc();
        _mm_mfence();
        turn = want + 1;
        want += 2;
    }
    return 0;
}

/** Counter of each processor minus that of processor 0, from the exchange with the shortest round trip. The true value
 * is at most half that round trip away. */
static void offsets(void)
{
    for (unsigned cpu = 1; cpu < inv_cpus; ++cpu) {
        LONG64 best = MAXLONG64, offset = 0;
        char key[40];
        stop = 0;
        turn = 0;
        const HANDLE other = CreateThread(NULL, 0, stamp_thread, (void *)(UINT_PTR)cpu, 0, NULL);
        if (!other) return;
        for (LONG64 round = 0; round < 2000; ++round) {
            const LONG64 before = (LONG64)__rdtsc();
            _mm_mfence();
            turn = 2 * round + 1;
            while (turn != 2 * round + 2) _mm_pause();
            const LONG64 after = (LONG64)__rdtsc();
            if (after - before < best) {
                best = after - before;
                offset = stamp - (before + (after - before) / 2);
            }
        }
        stop = 1;
        WaitForSingleObject(other, INFINITE);
        CloseHandle(other);
        snprintf(key, sizeof key, "tsc-offset.%03u", cpu);
        inv_line("time", key, "%lld:round-trip:%lld", offset, best);
    }
}

/** MPERF (@p which 0) or APERF (1) as RDPRU gives them to a program. */
static UINT64 performance(const void *rdpru, UINT64 which, DWORD *error)
{
    InvRegs r = {0};
    r.rcx = which;
    *error |= inv_try(rdpru, &r);
    return r.rdx << 32 | (UINT32)r.rax;
}

/** The time-stamp counter against the two counters of the clock the processor really had, over many times one action. What
 * a hypervisor takes from one of them and not from the others moves their ratio away from that of an action without exit. */
static void performance_counters(void)
{
    enum { Times = 1000 };
    static const BYTE code[] = {0x0f, 0x01, 0xfd};
    static const struct {
        const char *name;
        void (*run)(unsigned);
    } actions[] = {{"rdtsc", do_rdtsc}, {"cpuid", do_cpuid}, {"vmmcall", do_vmmcall}, {"ud2", do_ud2}};
    const void *rdpru = inv_code(code, sizeof code);
    for (unsigned a = 0; a < _countof(actions); ++a) {
        char key[40];
        DWORD error = 0;
        const UINT64 a0 = performance(rdpru, 1, &error), m0 = performance(rdpru, 0, &error), t0 = __rdtsc();
        for (unsigned n = 0; n < Times; ++n) actions[a].run(n);
        const UINT64 t = __rdtsc() - t0, m = performance(rdpru, 0, &error) - m0, p = performance(rdpru, 1, &error) - a0;
        snprintf(key, sizeof key, "performance.%s", actions[a].name);
        if (error) inv_line("time", key, "error:%08lX", error);
        else inv_line("time", key, "n:%u:tsc:%llu:mperf:%llu:aperf:%llu", (unsigned)Times, t, m, p);
    }
}

/** Rate of the time-stamp counter against Windows' clocks, and how often and how long a spinning program was away. */
static void rates(void)
{
    enum { Away = 20000 };
    LARGE_INTEGER frequency, q0, q1;
    FILETIME f0, f1;
    UINT64 longest = 0, gaps = 0;
    QueryPerformanceFrequency(&frequency);
    GetSystemTimePreciseAsFileTime(&f0);
    QueryPerformanceCounter(&q0);
    const UINT64 t0 = __rdtsc();
    UINT64 last = t0;
    do {
        const UINT64 now = __rdtsc();
        if (now - last > longest) longest = now - last;
        gaps += now - last > Away;
        last = now;
        QueryPerformanceCounter(&q1);
    } while (q1.QuadPart - q0.QuadPart < frequency.QuadPart / 2);
    GetSystemTimePreciseAsFileTime(&f1);
    const double seconds = (double)(q1.QuadPart - q0.QuadPart) / (double)frequency.QuadPart;
    const UINT64 wall = ((UINT64)f1.dwHighDateTime << 32 | f1.dwLowDateTime) - ((UINT64)f0.dwHighDateTime << 32 | f0.dwLowDateTime);
    inv_line("time", "tsc-rate", "per-qpc-second:%.0f:per-clock-second:%.0f", (double)(last - t0) / seconds,
             (double)(last - t0) / ((double)wall / 1e7));
    inv_line("time", "away", "gaps-over-%u-ticks:%llu:longest:%llu", (unsigned)Away, gaps, longest);
}

void inv_times(void)
{
    static const BYTE vmmcall_code[] = {0x0f, 0x01, 0xd9}, ud2_code[] = {0x0f, 0x0b};
    HANDLE counter = NULL;
    inv_at("times");
    vmmcall = inv_code(vmmcall_code, sizeof vmmcall_code);
    ud2 = inv_code(ud2_code, sizeof ud2_code);
    timer_resolution = (TimerResolution)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryTimerResolution");
    far_page = VirtualAlloc(NULL, (size_t)FarPages * Page, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    new_page = VirtualAlloc(NULL, (size_t)2 * Samples * FreshStep, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!far_page || !new_page || !timer_resolution) {
        inv_line("time", "cost", "error:%lu", GetLastError());
        return;
    }
    for (size_t i = 0; i < FarPages; ++i) far_page[i * Page] = 1;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    if (inv_cpus > 1) {
        const LONG64 before = count;
        counter = CreateThread(NULL, 0, count_thread, (void *)(UINT_PTR)(inv_cpus / 2), 0, NULL);
        while (counter && count == before) Sleep(1);
    }
    inv_pin(0);
    costs(counter != NULL);
    if (counter) {
        stop = 1;
        WaitForSingleObject(counter, INFINITE);
        CloseHandle(counter);
    }
    performance_counters();
    offsets();
    rates();
    VirtualFree(far_page, 0, MEM_RELEASE);
    VirtualFree(new_page, 0, MEM_RELEASE);
}
