/* hvcalls.c - a program that knows nothing of a hypervisor: it calls one function again and again and
 * counts. lab\hvorder.py on the analyst's PC finds it, arms a site at hvcalls.exe!target and compares.
 *
 * Usage: hvcalls.exe [--seconds N] [--every MS] [log-path]
 *   --seconds N  how long it runs, 1 to 86400; 600 without it
 *   --every MS   from one call to the next, 1 to 60000; 1000 without it: a record takes its time on
 *                the serial line (firmware\ip_order.h)
 *
 * Each call has the next number, from 0 on, in RCX, so the records of a site have consecutive numbers
 * unless one was lost, and its hits less the interrupted ones are the calls since it was armed. Between
 * two calls it computes in its own code, where it is met at CPL 3.
 *
 * Lines: `hvcalls begin pid= every=`, one `hvcalls calls=` every ten seconds, and at the end
 * `hvcalls-v1 result=DONE calls=`. Exit code: 0; 1 for a bad argument or a log that cannot be written. */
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
    char line[256];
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

int main(int argc, char **argv)
{
    const char *path = 0;
    long seconds = 600, every = 1000;
    LARGE_INTEGER hz;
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
