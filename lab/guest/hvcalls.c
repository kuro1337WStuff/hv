/* hvcalls.c - a program that knows nothing of a hypervisor: it calls one function again and again and
 * counts. lab\hvorder.py on the analyst's PC finds it, arms a site at hvcalls.exe!target and compares.
 * With --orders it calls functions of Windows' libraries and counts these, for `calls` of hvorder.py.
 *
 * Usage: hvcalls.exe [--seconds N] [--every MS] [log-path]
 *        hvcalls.exe --orders
 *   --seconds N  how long it runs, 1 to 86400; 600 without it
 *   --every MS   from one call to the next, 1 to 60000; 1000 without it: a record takes its time on
 *                the serial line (firmware\ip_order.h)
 *
 * Each call has the next number, from 0 on, in RCX, so the records of a site have consecutive numbers
 * unless one was lost, and its hits less the interrupted ones are the calls since it was armed. Between
 * two calls it computes in its own code, where it is met at CPL 3.
 *
 * Lines: `hvcalls begin pid= every=`, one `hvcalls calls=` every ten seconds, and at the end
 * `hvcalls-v1 result=DONE calls=`. Exit code: 0; 1 for a bad argument or a log that cannot be written.
 *
 * With --orders these come on the standard input, one in a line, and its end ends the program:
 *   round N MS   N passes. Each calls RtlCrc64 of ntdll once from `one` and twice from `two`, MulDiv of
 *                kernel32 from `scale`, bsearch of ntdll from `search`, which calls a function of this
 *                program back, htonl of ws2_32 from `net`, and Sleep of kernel32 for MS milliseconds from
 *                `wait`, not at all for 0
 *   fast N       RtlCrc64 N times from `fast`, without a rest
 *   spin 1|0     a thread that computes in this program's own code, where it is met at CPL 3; its end
 *   end
 * Each of these names is a function with one CALL into a library. They are alone in the section .places,
 * so a return address in there belongs to the one with the greatest `from=` below it. The addresses of the
 * libraries' functions are what GetProcAddress() says. What the C runtime calls is not counted.
 *
 * Lines: `hvcalls begin pid= base= bytes=`, a line `place= from= library= function= address=` for each,
 * `hvcalls ready`, and one for each order. `round= passes=` has the calls of this order from each place;
 * came=ADDRESS:N, how often the library has called back, and to where that returns; more=, those beyond
 * Came such addresses; and sum=, which has every result in it and is the same whenever N is. `fast= calls=
 * sum=` is alike. At the end `hvcalls-v1 result=DONE calls=`, with all of these calls. Exit code 1 also for
 * a bad order, and for a function that this Windows does not have. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *log_file;

/* Exported, so that the PC has its address from its own copy of the file. */
__declspec(dllexport) volatile LONG64 calls;
__declspec(dllexport) __declspec(noinline) void target(LONG64 number) { calls = number + 1; }
static void (*volatile call_target)(LONG64) = target;

static void say(const char *format, ...)
{
    char line[512];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    printf("%s\n", line);
    fflush(stdout);
    if (log_file) {
        fprintf(log_file, "%s\n", line);
        fflush(log_file);
    }
}
static LONG64 now_ms(LONG64 each)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart / each;
}

/* ---- --orders ---- */
enum { Crc64, Scale, Search, Net, Wait, Functions };
static struct { const char *library, *name; void *at; } function[Functions] = {
    [Crc64] = {"ntdll", "RtlCrc64", 0}, [Scale] = {"kernel32", "MulDiv", 0}, [Search] = {"ntdll", "bsearch", 0},
    [Net] = {"ws2_32", "htonl", 0}, [Wait] = {"kernel32", "Sleep", 0}};
enum { FromOne, FromTwo, FromScale, FromSearch, FromNet, FromWait, FromFast, Places };
static volatile LONG64 made[Places]; /* in this order; volatile, so each is counted behind its CALL and that is no JMP */
enum { Came = 8 };
static struct { void *back; LONG64 calls; } came[Came];
static LONG64 more;

static int __cdecl compare(const void *key, const void *entry)
{
    void *const back = _ReturnAddress();
    int i = 0;
    while (i < Came && came[i].back && came[i].back != back) ++i;
    if (i < Came) {
        came[i].back = back;
        ++came[i].calls;
    } else ++more;
    return *(const int *)key - *(const int *)entry;
}

typedef ULONG64 (NTAPI *Crc)(const void *, SIZE_T, ULONG64);
static const unsigned char bytes[16] = "hvcalls counts.";
static const int sorted[8] = {1, 2, 3, 5, 8, 13, 21, 34};
#pragma code_seg(push, ".places")
static __declspec(noinline) ULONG64 one(LONG64 number)
{
    const ULONG64 result = ((Crc)function[Crc64].at)(bytes, sizeof bytes, (ULONG64)number);
    ++made[FromOne];
    return result;
}
static __declspec(noinline) ULONG64 two(LONG64 number)
{
    const ULONG64 result = ((Crc)function[Crc64].at)(bytes, sizeof bytes / 2, (ULONG64)number);
    ++made[FromTwo];
    return result;
}
static __declspec(noinline) ULONG64 scale(LONG64 number)
{
    const int result = ((int (WINAPI *)(int, int, int))function[Scale].at)((int)number, 7, 3);
    ++made[FromScale];
    return (ULONG64)result;
}
static __declspec(noinline) ULONG64 search(LONG64 number)
{
    const int key = (int)(number % 35);
    const int *const found = ((void *(__cdecl *)(const void *, const void *, size_t, size_t, int (__cdecl *)(const void *, const void *)))
                                  function[Search].at)(&key, sorted, sizeof sorted / sizeof *sorted, sizeof *sorted, compare);
    ++made[FromSearch];
    return found ? (ULONG64)(found - sorted) + 1 : 0;
}
static __declspec(noinline) ULONG64 net(LONG64 number)
{
    const ULONG result = ((ULONG (WINAPI *)(ULONG))function[Net].at)((ULONG)number);
    ++made[FromNet];
    return result;
}
static __declspec(noinline) ULONG64 wait(LONG64 ms)
{
    ((void (WINAPI *)(DWORD))function[Wait].at)((DWORD)ms);
    ++made[FromWait];
    return 0;
}
static __declspec(noinline) ULONG64 fast(LONG64 number)
{
    const ULONG64 result = ((Crc)function[Crc64].at)(bytes, sizeof bytes / 4, (ULONG64)number);
    ++made[FromFast];
    return result;
}
#pragma code_seg(pop)
static const struct { const char *name; int calls; ULONG64 (*from)(LONG64); } place[Places] = {
    [FromOne] = {"one", Crc64, one}, [FromTwo] = {"two", Crc64, two}, [FromScale] = {"scale", Scale, scale},
    [FromSearch] = {"search", Search, search}, [FromNet] = {"net", Net, net}, [FromWait] = {"wait", Wait, wait},
    [FromFast] = {"fast", Crc64, fast}};

static volatile LONG spinning;
static DWORD WINAPI spin(void *unused)
{
    (void)unused;
    while (spinning) _mm_pause();
    return 0;
}
static ULONG64 mixed(ULONG64 sum, int from, LONG64 number) { return _rotl64(sum, 7) + place[from].from(number); }

static int take_orders(void)
{
    unsigned char *const base = (unsigned char *)GetModuleHandleW(0);
    const IMAGE_NT_HEADERS *const head = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    char line[128], back[Came * 32];
    LONG64 all = 0;
    unsigned rounds = 0, fasts = 0;
    HANDLE spinner = 0;
    say("hvcalls begin pid=%lu base=%llx bytes=%lx", GetCurrentProcessId(), (ULONG64)base, head->OptionalHeader.SizeOfImage);
    for (int i = 0; i < Functions; ++i) {
        const HMODULE from = LoadLibraryA(function[i].library);
        if (from) function[i].at = (void *)GetProcAddress(from, function[i].name);
        if (!function[i].at) { say("hvcalls-v1 result=MISSING function=%s", function[i].name); return 1; }
    }
    for (int i = 0; i < Places; ++i)
        say("place=%s from=%llx library=%s function=%s address=%llx", place[i].name, (ULONG64)place[i].from,
            function[place[i].calls].library, function[place[i].calls].name, (ULONG64)function[place[i].calls].at);
    say("hvcalls ready");
    while (fgets(line, sizeof line, stdin)) {
        LONG64 times = 0;
        long ms = 0;
        ULONG64 sum = 0;
        if (sscanf(line, "round %lld %ld", &times, &ms) == 2 && times > 0 && ms >= 0) {
            size_t used = 0;
            for (LONG64 i = 0; i < times; ++i) {
                sum = mixed(mixed(mixed(sum, FromOne, i), FromTwo, i), FromTwo, ~i);
                sum = mixed(mixed(mixed(sum, FromScale, i), FromSearch, i), FromNet, i);
                if (ms) (void)place[FromWait].from(ms);
            }
            back[0] = 0;
            for (int i = 0; i < Came && came[i].back; ++i)
                used += (size_t)snprintf(back + used, sizeof back - used, "%s%llx:%lld", i ? "," : "", (ULONG64)came[i].back, came[i].calls);
            say("round=%u passes=%lld one=%lld two=%lld scale=%lld search=%lld net=%lld wait=%lld came=%s more=%lld sum=%016llx", ++rounds,
                times, made[FromOne], made[FromTwo], made[FromScale], made[FromSearch], made[FromNet], made[FromWait], back, more, sum);
        } else if (sscanf(line, "fast %lld", &times) == 1 && times > 0) {
            for (LONG64 i = 0; i < times; ++i) sum = mixed(sum, FromFast, i);
            say("fast=%u calls=%lld sum=%016llx", ++fasts, made[FromFast], sum);
        } else if (!strncmp(line, "spin ", 5)) {
            InterlockedExchange(&spinning, line[5] == '1');
            if (spinning && !spinner) spinner = CreateThread(0, 0, spin, 0, 0, 0);
            else if (!spinning && spinner) {
                WaitForSingleObject(spinner, INFINITE);
                CloseHandle(spinner);
                spinner = 0;
            }
            say("spin=%d", spinner != 0);
        } else if (!strncmp(line, "end", 3)) {
            break;
        } else {
            say("hvcalls-v1 result=BAD order=%.40s", line);
            return 1;
        }
        for (int i = 0; i < Places; ++i) { all += made[i]; made[i] = 0; }
        for (int i = 0; i < Came; ++i) came[i].calls = 0;
        more = 0;
    }
    say("hvcalls-v1 result=DONE calls=%lld", all);
    return 0;
}

int main(int argc, char **argv)
{
    const char *path = 0;
    long seconds = 600, every = 1000;
    LARGE_INTEGER hz;
    if (argc == 2 && !strcmp(argv[1], "--orders")) return take_orders();
    for (int a = 1; a < argc; ++a) {
        char *end = "";
        if (!strcmp(argv[a], "--seconds") && a + 1 < argc) seconds = strtol(argv[++a], &end, 10);
        else if (!strcmp(argv[a], "--every") && a + 1 < argc) every = strtol(argv[++a], &end, 10);
        else if (argv[a][0] == '-' || path) end = "?";
        else path = argv[a];
        if (*end || seconds < 1 || seconds > 86400 || every < 1 || every > 60000) {
            fprintf(stderr, "hvcalls: bad argument %s\n", argv[a]);
            return 1;
        }
    }
    if (path && !(log_file = fopen(path, "w"))) { fprintf(stderr, "hvcalls: cannot open %s\n", path); return 1; }
    QueryPerformanceFrequency(&hz);
    const LONG64 each = hz.QuadPart / 1000, begin = now_ms(each);
    LONG64 number = 0, told = 0;
    say("hvcalls begin pid=%lu every=%ld", GetCurrentProcessId(), every);
    for (LONG64 at = 0; at < 1000 * (LONG64)seconds; at = now_ms(each) - begin) {
        if (at >= number * every) call_target(number++);
        if (at >= told + 10000) { told = at; say("hvcalls calls=%lld", calls); }
        for (int i = 0; i < 100000; ++i) _mm_pause();
    }
    say("hvcalls-v1 result=DONE calls=%lld", calls);
    if (log_file && fclose(log_file)) { fprintf(stderr, "hvcalls: log write failed\n"); return 1; }
    return 0;
}
