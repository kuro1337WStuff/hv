/* hvsite.c - arms a hidden breakpoint of the in-place hypervisor in this very program and compares
 * its hits with the calls that the program has counted (contract: firmware\ip_orders.h).
 *
 * Usage: hvsite.exe [--calls N] [log-path]
 *   --calls N  calls of each thread, 1 to 1000000; 10000 without it
 *
 * 1. One processor, no site: N calls, and the exits they cost.
 * 2. The site is armed at the first instruction of target(). The same N calls again.
 * 3. Two threads for each processor call it N times each: one bound to its processor, one free to
 *    move, so a hit can be interrupted on one processor and come back on another.
 * 4. The counters of every processor and the records that are left are read. The site is disarmed.
 * 5. As 1.
 *
 * PASS: hits less interrupted hits are the calls, in all, and on each processor at least those of
 * its bound thread; every record names this process, this function and one of its callers; 1 and 5
 * cost less than one exit for ten calls, 2 at least one for each. Windows has exits of its own, so
 * those numbers are printed and only bounded. `waits` is how often the guest has left the site no
 * register on that processor: with the hits short of the calls, it is the first thing to look at.
 *
 * The session of the wire is one for the machine: nothing else may use it meanwhile. The log of the
 * hypervisor gets the three HV:WIRE: lines of one hvwire run, one HV:IP:SITE:ARM and one
 * HV:IP:SITE:DISARM.
 * Exit code: 0 PASS, 1 FAIL (also a bad argument), 2 NOHV: nobody has answered. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/ip_orders.h"

enum { MOST_CPUS = 32, MOST_THREADS = 2 * MOST_CPUS, WAIT_MS = 120000 };

/* A caller of target(). */
typedef struct {
    volatile LONG64 calls;
    DWORD_PTR bound; /* affinity, 0 for free */
    char pad[48];    /* a cache line of its own */
} Caller;
static Caller callers[MOST_THREADS + 1]; /* the last one: the first thread, for 1, 2 and 5 */
static LONG64 calls_each = 10000;
static HANDLE begin;
static FILE *log_file;
static int failures;
static IpOrderClient client;

static void say(const char *format, ...)
{
    char line[512];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    printf("hvsite %s\n", line);
    if (log_file) fprintf(log_file, "hvsite %s\n", line);
}
static void bad(const char *what) { ++failures; say("WRONG %s", what); }

/* The function with the site. The number makes the registers of each call others than those of the
 * last one: the hypervisor takes a site down whose hits seem to make no progress. */
__declspec(noinline) static void target(Caller *who, LONG64 number)
{
    if (number >= 0) ++who->calls;
}
static void (*volatile call_target)(Caller *, LONG64) = target;
static void call_all(Caller *who) { for (LONG64 n = 0; n < calls_each; ++n) call_target(who, n); }

static DWORD WINAPI thread(void *arg)
{
    Caller *who = arg;
    if (who->bound && !SetThreadAffinityMask(GetCurrentThread(), who->bound)) return 1;
    if (WaitForSingleObject(begin, WAIT_MS) != WAIT_OBJECT_0) return 1;
    call_all(who);
    return 0;
}

/* VMMCALL that nobody intercepts raises #UD: the registers are as they were, and R10 says so. */
static void send(IpOrderCall *call)
{
    __try {
        ip_order_call(call);
    } __except (GetExceptionCode() == EXCEPTION_ILLEGAL_INSTRUCTION ? EXCEPTION_EXECUTE_HANDLER
                                                                    : EXCEPTION_CONTINUE_SEARCH) {
    }
}
/* @return 1: done. Anything else is a failure with its line. */
static int order(IpOrderCall *call, IpOrderKind kind, unsigned site, unsigned index, uint64_t rdx, uint64_t r8)
{
    static const char *const names[] = {"ASK", "ARM", "DISARM", "SITE", "COUNT", "TAKE", "WORDS", "WAITS"};
    char why[17];
    const IpOrderResult got = ip_order_send(&client, call, kind, site, 3, index, rdx, r8);
    if (got == IpOrderDone) return 1;
    if (got == IpOrderRefused) ip_order_text(call, why);
    else strcpy(why, got == IpOrderRejected ? "REJECTED" : "NO ANSWER");
    ++failures;
    say("WRONG order=%s why=%s", names[kind], why);
    return 0;
}

/* The exits of this processor for calls_each calls. The first thread stays on it all the time. */
static void cost(const char *when, int armed)
{
    IpOrderCall call;
    if (!order(&call, IpOrderAsk, 0, 0, 0, 0)) return;
    const uint64_t before = call.r9;
    call_all(&callers[MOST_THREADS]);
    if (!order(&call, IpOrderAsk, 0, 0, 0, 0)) return;
    const uint64_t exits = call.r9 - before - 1; /* the question is one */
    say("cost when=%s calls=%lld exits=%llu", when, calls_each, exits);
    if (armed ? exits < (uint64_t)calls_each : exits * 10 >= (uint64_t)calls_each) bad(armed ? "a call without an exit" : "exits without a site");
}

static void run_threads(unsigned cpus)
{
    HANDLE handles[MOST_THREADS];
    unsigned made = 0;
    begin = CreateEventA(0, TRUE, FALSE, 0);
    for (; begin && made < 2 * cpus; ++made) {
        callers[made].bound = made < cpus ? (DWORD_PTR)1 << made : 0;
        handles[made] = CreateThread(0, 0, thread, &callers[made], 0, 0);
        if (!handles[made]) break;
    }
    if (made != 2 * cpus) bad("a thread was not made");
    if (begin) SetEvent(begin);
    if (made && WaitForMultipleObjects(made, handles, TRUE, WAIT_MS) != WAIT_OBJECT_0) bad("a thread did not end");
    for (unsigned i = 0; i < made; ++i) {
        DWORD code = 1;
        if (!GetExitCodeThread(handles[i], &code) || code) bad("a thread did not run");
        CloseHandle(handles[i]);
    }
    if (begin) CloseHandle(begin);
}

static void compare_counts(unsigned site, unsigned cpus)
{
    IpOrderCall call;
    uint64_t hits = 0, interrupted = 0, foreign = 0, waited = 0, calls = 0;
    for (unsigned i = 0; i <= MOST_THREADS; ++i) calls += (uint64_t)callers[i].calls;
    calls -= (uint64_t)calls_each; /* those before the site was armed */
    for (unsigned i = 0; i < cpus; ++i) {
        IpOrderCall waits;
        if (!order(&call, IpOrderCount, site, i, 0, 0) || !order(&waits, IpOrderWaits, site, i, 0, 0)) return;
        say("cpu=%u hits=%llu interrupted=%llu foreign=%llu waits=%llu kicked=%llu", i, call.rdx, call.r8, call.r9, waits.rdx, waits.r9);
        if (call.rdx - call.r8 < (uint64_t)calls_each) bad("fewer hits on a processor than its own thread has calls");
        hits += call.rdx; interrupted += call.r8; foreign += call.r9; waited += waits.rdx;
    }
    say("all calls=%llu ran=%llu hits=%llu interrupted=%llu foreign=%llu waits=%llu", calls, hits - interrupted, hits, interrupted, foreign, waited);
    if (hits - interrupted != calls) bad("hits and calls differ");
}

/* The records that waited: the first hits since the site was armed. */
static void check_records(unsigned site, uint64_t id, uint64_t process, unsigned cpus)
{
    union { IpDebugRecord record; uint64_t word[IpRecordWords + 2]; } r;
    const IpDebugRecord *got = &r.record;
    const uint64_t image = (uint64_t)GetModuleHandleA(0);
    const uint64_t image_end = image + ((const IMAGE_NT_HEADERS64 *)(image + ((const IMAGE_DOS_HEADER *)image)->e_lfanew))->OptionalHeader.SizeOfImage;
    IpOrderCall call;
    unsigned n = 0, wrong = 0;
    for (;; ++n) {
        if (!order(&call, IpOrderTake, 0, 0, 0, 0)) return;
        if (!call.rdx) break;
        for (unsigned i = 0; i < IpRecordWords; i += 3) {
            if (!order(&call, IpOrderWords, 0, i, 0, 0)) return;
            r.word[i] = call.rdx; r.word[i + 1] = call.r8; r.word[i + 2] = call.r9;
        }
        const uint64_t who = got->reg[1] - (uint64_t)callers; /* RCX */
        /* The word on top of the stack at the first instruction is the return address. */
        const int same = got->rip == (uint64_t)target && got->cr3 >> 12 << 12 == process && got->cpl == 3 && got->cpu < cpus &&
                         got->site == site && (uint64_t)got->id == id && who < sizeof callers && who % sizeof(Caller) == 0 &&
                         got->reg[2] < (uint64_t)calls_each && got->words && got->stack[0] >= image && got->stack[0] < image_end;
        wrong += !same;
        if (n < 4 || !same)
            say("record n=%u cpu=%u tsc=%llu rip=%llx rcx=%llx rdx=%llu rsp=%llx rflags=%llx state=%lx words=%u stack=%llx %s", n,
                got->cpu, got->tsc, got->rip, got->reg[1], got->reg[2], got->reg[4], got->rflags, got->state, got->words,
                got->stack[0], same ? "OK" : "WRONG");
        if (n == 4 * IpDebugRecords) { bad("records without end"); return; }
    }
    say("records taken=%u wrong=%u lost=%llu", n, wrong, call.r8);
    if (!n || wrong) bad(n ? "a record is wrong" : "no record");
}

static int run(void)
{
    SYSTEM_INFO info;
    IpOrderCall call;
    GetSystemInfo(&info);
    const unsigned cpus = info.dwNumberOfProcessors;
    client.send = send;
    client.tag = 0x48565354; /* "HVST" */
    IpOrderResult got = ip_order_open(&client, &call);
    if (got == IpOrderNobody) return 2;
    if (got != IpOrderDone) { bad("the session was refused"); return 1; }
    if (cpus > MOST_CPUS || !SetThreadAffinityMask(GetCurrentThread(), 1)) bad("the processors");
    else if (order(&call, IpOrderAsk, 0, 0, 0, 0)) {
        const uint64_t process = call.rdx;
        say("process=%llx processors=%llu target=%llx", process, call.r8, (uint64_t)target);
        if (call.r8 != cpus) bad("the hypervisor has another number of processors");
        else {
            cost("before", 0);
            if (order(&call, IpOrderArm, 0, 0, (uint64_t)target, process)) {
                const unsigned site = (unsigned)call.rdx;
                const uint64_t id = call.r8;
                say("armed site=%u id=%llu", site, id);
                cost("armed", 1);
                run_threads(cpus);
                if (order(&call, IpOrderSite, site, 0, 0, 0)) {
                    say("site down=%llu held=%llu", call.rdx, call.r9);
                    if (call.rdx) bad("the hypervisor has taken the site down");
                }
                compare_counts(site, cpus);
                check_records(site, id, process, cpus);
                if (order(&call, IpOrderDisarm, site, 0, 0, 0)) say("disarmed site=%u", site);
                cost("after", 0);
            }
        }
    }
    if (ip_order_close(&client, &call) != IpOrderDone) bad("the session did not end");
    return failures != 0;
}

int main(int argc, char **argv)
{
    static const char *const names[] = {"PASS", "FAIL", "NOHV"};
    const char *path = 0;
    int result;
    for (int a = 1; a < argc; ++a) {
        char *end = "";
        if (!strcmp(argv[a], "--calls") && a + 1 < argc) calls_each = strtol(argv[++a], &end, 10);
        else if (argv[a][0] == '-' || path) end = "?";
        else path = argv[a];
        if (*end || calls_each < 1 || calls_each > 1000000) { fprintf(stderr, "hvsite: bad argument %s\n", argv[a]); return 1; }
    }
    if (path && !(log_file = fopen(path, "w"))) { fprintf(stderr, "hvsite: cannot open %s\n", path); return 1; }
    result = run();
    printf("hvsite-v1 result=%s\n", names[result]);
    if (log_file) {
        fprintf(log_file, "hvsite-v1 result=%s\n", names[result]);
        if (fclose(log_file)) fprintf(stderr, "hvsite: log write failed\n");
    }
    return result;
}
