/* hvonecall.c - how long one call of a function takes that an analysis has a trap on. It asks no hypervisor and knows of none.
 * lab/trap_parts.py sets its times against what the hypervisor says of the same calls.
 *
 * Usage: hvonecall.exe         orders come on the standard input, one in a line; its end ends the program
 *   spin 1|0         a thread that computes in this program's own code, where `find` of hvorder.py meets it at CPL 3; and its end
 *   calls PHASE N    N calls of `site` and N of `ran`, in turn, each timed. PHASE is a word for the reader
 *   writes PHASE N   N writes to the page of `ran`, each timed. In front of each one `ran` is called, not timed
 *   end
 *
 * hvonecall.asm makes the same code page twice, each alone in its section. The trap is at `site`; `ran` never has one. Both pages are made
 * private to this process before the first order, so that no later write gives them another frame.
 *
 * Every call of `site` is timed, also the first one behind a rest: only so can the sum of the times be set against sums of the hypervisor.
 * One thread on the highest processor measures, for the image of this repository answers orders on processor 0.
 * RDTSCP waits until "all older instructions" have retired (24594 Rev. 3.39, physical p. 1771), RDTSC does not (p. 1769); LFENCE keeps the
 * access behind the first of them where it serializes dispatch, which `lfence=1` says (p. 1548). A time this short "is not guaranteed to be
 * identical each time it is made" (24593 Rev. 3.46, physical p. 887), so there are many, and every one is printed.
 * There is a rest of REST_MS in front of every CALLS calls and every WRITES writes. It is for the hypervisor of this repository: traps that
 * take most of the time are paused (ip_trap.h), and more than IpTrackCycles writes without a quiet second open a page (ip_track.h).
 *
 * Lines: `hvonecall begin pid= base= bytes=`, `place= address=` for site and ran, `processors measured= lfence= rest= calls= writes=`,
 * `hvonecall ready`. Then for the orders
 *   time phase= op=call|write page= n= values=     every time in TSC ticks, in the order they were taken
 *   done=calls|writes phase= n= wrong= ms=         `wrong`: calls that returned something else
 *   spin=
 * and at the end `hvonecall-v1 result=DONE`. Exit code: 0; 1 for a bad order, or if something that this program needs is missing. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PAGE = 0x1000, WRITTEN = 0x800, MOST = 2000, CALLS = 24, WRITES = 6, REST_MS = 1200 };
enum { Site, Ran, Pages };

/* hvonecall.asm */
extern unsigned char site_begin[PAGE], ran_begin[PAGE];
ULONG64 site_call(ULONG64 x);
ULONG64 ran_call(ULONG64 x);

static ULONG64 took[Pages][MOST], wrong;
static volatile LONG spinning;

/** End the program: something that it needs is not there. */
static void missing(const char *what)
{
    printf("hvonecall-v1 result=MISSING what=%s error=%lu\n", what, GetLastError());
    exit(1);
}
static double ms_since(LARGE_INTEGER begun)
{
    LARGE_INTEGER now, hz;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&hz);
    return (double)(now.QuadPart - begun.QuadPart) * 1000.0 / (double)hz.QuadPart;
}
static void protect(void *page, DWORD how)
{
    DWORD before;
    if (!VirtualProtect(page, PAGE, how, &before)) missing("protection");
}
/** Give both code pages frames of their own: the first write to a page of a file does that, and leaves the bytes as they are. */
static void own_pages(void)
{
    unsigned char *const page[] = {site_begin, ran_begin};
    for (int i = 0; i < Pages; ++i) {
        protect(page[i], PAGE_EXECUTE_READWRITE);
        *(volatile unsigned char *)(page[i] + WRITTEN) = page[i][WRITTEN];
        protect(page[i], PAGE_EXECUTE_READ);
    }
}

/** @return TSC ticks of one call. */
static ULONG64 one_call(unsigned page, ULONG64 x)
{
    ULONG64 (*const run)(ULONG64) = page == Site ? site_call : ran_call;
    unsigned cpu;
    _mm_lfence();
    const ULONG64 from = __rdtscp(&cpu);
    _mm_lfence();
    const ULONG64 result = run(x);
    const ULONG64 to = __rdtscp(&cpu);
    _mm_lfence();
    wrong += result != 3 * x + 1;
    return to - from;
}
static ULONG64 one_write(void)
{
    volatile unsigned char *const byte = ran_begin + WRITTEN;
    unsigned cpu;
    wrong += ran_call(1) != 4;
    _mm_lfence();
    const ULONG64 from = __rdtscp(&cpu);
    _mm_lfence();
    *byte = 0xcc; /* what it has already */
    const ULONG64 to = __rdtscp(&cpu);
    _mm_lfence();
    return to - from;
}
static void print_times(const char *phase, const char *op, unsigned page, unsigned n)
{
    printf("time phase=%s op=%s page=%s n=%u values=", phase, op, page == Site ? "site" : "ran", n);
    for (unsigned i = 0; i < n; ++i) printf(i ? ",%llu" : "%llu", took[page][i]);
    printf("\n");
}
static void calls(const char *phase, unsigned n)
{
    for (unsigned i = 0; i < n; ++i) {
        if (i % CALLS == 0) Sleep(REST_MS);
        const unsigned first = i & 1; /* so neither page always comes first */
        took[first][i] = one_call(first, i);
        took[!first][i] = one_call(!first, i);
    }
    print_times(phase, "call", Site, n);
    print_times(phase, "call", Ran, n);
}
static void writes(const char *phase, unsigned n)
{
    protect(ran_begin, PAGE_EXECUTE_READWRITE);
    ran_begin[WRITTEN] = 0xcc; /* the first write behind protect() is a page fault of Windows */
    for (unsigned i = 0; i < n; ++i) {
        if (i % WRITES == 0) Sleep(REST_MS);
        took[Ran][i] = one_write();
    }
    protect(ran_begin, PAGE_EXECUTE_READ);
    print_times(phase, "write", Ran, n);
}

static DWORD WINAPI spin(void *unused)
{
    (void)unused;
    while (spinning) _mm_pause();
    return 0;
}
static void processor(void)
{
    DWORD_PTR mine, all, highest;
    int info[4];
    if (!GetProcessAffinityMask(GetCurrentProcess(), &mine, &all) || !(mine & (mine - 1))) missing("processors");
    for (highest = (DWORD_PTR)1 << 63; !(highest & mine); highest >>= 1) {}
    if (!SetThreadAffinityMask(GetCurrentThread(), highest) || !SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST)) missing("processors");
    __cpuid(info, (int)0x80000001);
    if (!(info[3] >> 27 & 1)) missing("rdtscp"); /* 24593 Rev. 3.46, physical p. 887 */
    __cpuid(info, (int)0x80000000);
    int serializes = 0;
    if ((unsigned)info[0] >= 0x80000021) {
        __cpuid(info, (int)0x80000021);
        serializes = info[0] >> 2 & 1;
    }
    printf("processors measured=%llx lfence=%d rest=%d calls=%d writes=%d\n", (ULONG64)highest, serializes, REST_MS, CALLS, WRITES);
}

int main(void)
{
    unsigned char *const base = (unsigned char *)GetModuleHandleW(0);
    const IMAGE_NT_HEADERS *const head = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    char line[128], phase[16];
    HANDLE spinner = 0;
    LARGE_INTEGER begun;
    printf("hvonecall begin pid=%lu base=%llx bytes=%lx\n", GetCurrentProcessId(), (ULONG64)base, head->OptionalHeader.SizeOfImage);
    own_pages();
    printf("place=site address=%llx\nplace=ran address=%llx\n", (ULONG64)(ULONG_PTR)site_call, (ULONG64)(ULONG_PTR)ran_call);
    processor();
    printf("hvonecall ready\n");
    fflush(stdout);
    while (fgets(line, sizeof line, stdin)) {
        const char *done = 0;
        unsigned n = 0;
        QueryPerformanceCounter(&begun);
        wrong = 0;
        if (sscanf(line, "calls %15s %u", phase, &n) == 2 && n && n <= MOST) {
            calls(phase, n);
            done = "calls";
        } else if (sscanf(line, "writes %15s %u", phase, &n) == 2 && n && n <= MOST) {
            writes(phase, n);
            done = "writes";
        } else if (!strncmp(line, "spin ", 5)) {
            InterlockedExchange(&spinning, line[5] == '1');
            if (spinning && !spinner) {
                spinner = CreateThread(0, 0, spin, 0, 0, 0);
                if (!spinner) missing("thread");
            } else if (!spinning && spinner) {
                WaitForSingleObject(spinner, INFINITE);
                CloseHandle(spinner);
                spinner = 0;
            }
            printf("spin=%d\n", spinner != 0);
        } else if (!strncmp(line, "end", 3)) {
            break;
        } else {
            printf("hvonecall-v1 result=BAD order=%s", line);
            return 1;
        }
        if (done) printf("done=%s phase=%s n=%u wrong=%llu ms=%.1f\n", done, phase, n, wrong, ms_since(begun));
        fflush(stdout);
    }
    printf("hvonecall-v1 result=DONE\n");
    return 0;
}
