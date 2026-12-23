/* userprobe.c - what a normal Windows program can do that has stopped the board.
 *
 * A console program for Windows x64: no driver, no administrator rights. Each
 * case does one thing with the processor's debug facilities, or at the edge of
 * 32-bit code, and compares what it sees with what a machine without the
 * hypervisor shows. There every case ends with OK. In a virtual machine of
 * another hypervisor that need not hold for `svm-cpl3`.
 *
 * Usage: userprobe.exe [--log PATH] [--tag NAME] [--seconds N] [--run N] all | <case>...
 *   all         every case, in the order of the table `cases`
 *   --log PATH  also append every line to PATH, written through to the disk and
 *               flushed before the program goes on
 *   --tag NAME  names the run in its first line (letters, digits, . - _)
 *   --seconds N how long `ticks` computes, 1 to 600, default 40
 *   --run N     the number that `disk-write` writes into its file and `disk-read` wants there, default 1
 *
 * Lines (the parser and its tests are lab/tests/userprobe_log_test.py):
 *   USERPROBE:RUN:V=1:TAG=..:REV=..:WINDOWS=..:ADMIN=..:WORDS=<case>,<case>
 *   USERPROBE:<case>:BEGIN              on the disk before the case does anything
 *   USERPROBE:<case>:AT=<address>       `step-*` and `dr7-300-step`: where the instruction is that comes next, so that a
 *                                       stop of the board can be tied to it
 *   USERPROBE:ticks:CPU=<k>:<values>    `ticks` only, one for each processor
 *   USERPROBE:<case>:OK:<values>        or :WRONG:<values>
 *   USERPROBE:END:ok=<n>:wrong=<n>
 * So the last line of a log without END names the case that ended the machine.
 *
 * Exit code: 0 every case OK; 1 a case WRONG; 2 wrong arguments, or a line did
 * not reach the log (then the case is not started); 3 an exception that no case
 * expects, or a thread that did not answer: a WRONG line, and no END.
 *
 * Rules used, AMD APM vol. 2 (24593 Rev. 3.46), physical pages: a single step
 * traps after the instruction and sets DR6.BS, bit 14 (857, 872); an instruction
 * breakpoint is reported before the instruction and RF = 1 passes it (869); a
 * data breakpoint is reported after the access (870); DR6 bit n tells which of
 * DR0-DR3 matched (857); DR7 fields (859, 860); DebugCtl bit 0 LBR and bit 1 BTF
 * (862). That Windows turns DR7 bits 8 and 9 into those two bits is no rule of
 * the processor: only the serial log of a board without the MSR shows it. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <psapi.h>
#include <intrin.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef USERPROBE_REV
#define USERPROBE_REV "unknown"
#endif

typedef unsigned long long UINT64_;

/* userprobe.asm */
void up_step_jump(const void *code, UINT64_ *back);
void up_step_store(void *to, unsigned value);
unsigned up_insn(void);
unsigned up_data(volatile unsigned *at);
void up_store(volatile UINT64_ *to, UINT64_ value);
void up_ss_ud2(void);
void up_vmmcall(UINT64_ regs[16]);
void up_compat(unsigned eip, void *low_stack, UINT64_ *saved_rsp);
extern const unsigned char up_step_store_at[], up_step_stored[], up_insn_at[], up_data_read1[], up_data_write1[], up_data_read2[],
    up_data_write2[], up_store_after[], up_ud2_at[], up_vmmcall_at[], up_compat_back[];
#define AT(label) ((UINT64_)(ULONG_PTR)(label))

#define EFLAGS_TF 0x100u
#define EFLAGS_RF 0x10000u
#define DR6_BS 0x4000u
#define DR6_CAUSES 0xe00fu /* BT, BS, BD, B3-B0 (APM vol. 2 pp. 857, 858) */
#define PAGE 4096u
#define PATIENCE_MS 60000u

/* NOP; MOV EAX,12345678h; ADD EAX,1; RET. Stepped: a trap at every offset of
 * code_steps[] and one at the return address. */
#define CODE_BYTES 0x90, 0xb8, 0x78, 0x56, 0x34, 0x12, 0x05, 0x01, 0x00, 0x00, 0x00, 0xc3
#define CODE_RESULT 0x12345679u
static const unsigned char code_bytes[] = { CODE_BYTES };
static const unsigned char code_steps[] = { 0, 1, 6, 11 };
#define STEPS (sizeof code_steps + 1u)

/* The same code in a page of this image that nothing else reads or executes,
 * with 32 unused pages on each side. Windows may still have mapped it before it
 * is used (seen in some runs, cause not known): case_step_new_page unmaps it. */
#define COLD_MARGIN (32u * PAGE)
#pragma section("cold", read, execute)
__declspec(allocate("cold")) __declspec(align(4096))
static const unsigned char cold_pages[2 * COLD_MARGIN + PAGE] = { [COLD_MARGIN] = CODE_BYTES };

/* ---- the log ---- */
static HANDLE log_file = INVALID_HANDLE_VALUE;

/** Print one line; with --log it is on the disk when this returns, or the program ends with code 2. */
static void emit(const char *format, ...)
{
    char line[1024];
    DWORD done = 0;
    va_list values;
    va_start(values, format);
    int n = vsnprintf(line, sizeof line - 2, format, values);
    va_end(values);
    if (n < 0 || n >= (int)sizeof line - 2) ExitProcess(2);
    line[n++] = '\r';
    line[n++] = '\n';
    (void)WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, (DWORD)n, &done, NULL);
    if (log_file == INVALID_HANDLE_VALUE) return;
    if (!WriteFile(log_file, line, (DWORD)n, &done, NULL) || done != (DWORD)n || !FlushFileBuffers(log_file)) {
        fprintf(stderr, "userprobe: the log does not take a line, error %lu\n", GetLastError());
        ExitProcess(2);
    }
}

/* ---- exceptions ---- */
enum { CatchNone, CatchStep, CatchInsnBreak, CatchDataBreak, CatchSkip, CatchEdge };
#define TRAPS 16u

/** What the handler expects and what it saw. One case at a time uses it. */
static struct {
    DWORD thread;            /* the only thread whose exceptions are expected */
    unsigned kind, most;     /* Catch*; more than `most` of them are an error */
    UINT64_ stop;            /* CatchStep: the address where stepping ends. CatchSkip: the only address expected */
    unsigned skip;           /* CatchSkip: bytes of the instruction to pass */
    DWORD code;              /* of the last exception, with its first two parameters */
    ULONG_PTR info[2];
    unsigned n;
    UINT64_ rip[TRAPS], dr6[TRAPS];
    UINT64_ rsp;             /* CatchEdge: the stack to go back to; then the registers of the 32-bit code */
    UINT64_ rax, rbx, rdx;
} seen;
static const char *current_case = "none";

static void expect(DWORD thread, unsigned kind, unsigned most)
{
    memset(&seen, 0, sizeof seen);
    seen.thread = thread;
    seen.most = most;
    seen.kind = kind;
}

/** End the program from inside a case: its state is no longer known. */
static void give_up(const char *format, UINT64_ a, UINT64_ b)
{
    char values[128];
    snprintf(values, sizeof values, format, a, b);
    emit("USERPROBE:%s:WRONG:%s", current_case, values);
    TerminateProcess(GetCurrentProcess(), 3);
}

static LONG CALLBACK on_exception(EXCEPTION_POINTERS *info)
{
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    CONTEXT *c = info->ContextRecord;
    if (code < 0x80000000u) return EXCEPTION_CONTINUE_SEARCH; /* debug output and the like */
    if (GetCurrentThreadId() == seen.thread && seen.n < seen.most) {
        if (seen.n < TRAPS) { seen.rip[seen.n] = c->Rip; seen.dr6[seen.n] = c->Dr6; }
        ++seen.n;
        seen.code = code;
        for (unsigned i = 0; i < 2; ++i)
            seen.info[i] = i < info->ExceptionRecord->NumberParameters ? info->ExceptionRecord->ExceptionInformation[i] : 0;
        switch (seen.kind) {
        case CatchStep:
            if (code != (DWORD)EXCEPTION_SINGLE_STEP) break;
            if (c->Rip == seen.stop) c->EFlags &= ~EFLAGS_TF;
            else c->EFlags |= EFLAGS_TF;
            return EXCEPTION_CONTINUE_EXECUTION;
        case CatchInsnBreak: /* reported before the instruction: RF lets it run */
            if (code != (DWORD)EXCEPTION_SINGLE_STEP) break;
            c->EFlags |= EFLAGS_RF;
            return EXCEPTION_CONTINUE_EXECUTION;
        case CatchDataBreak:
            if (code != (DWORD)EXCEPTION_SINGLE_STEP) break;
            return EXCEPTION_CONTINUE_EXECUTION;
        case CatchSkip: /* Windows reports a #GP as a privileged instruction or as an access violation */
            if (c->Rip != seen.stop || (code != (DWORD)EXCEPTION_ILLEGAL_INSTRUCTION && code != (DWORD)EXCEPTION_PRIV_INSTRUCTION &&
                                        code != (DWORD)EXCEPTION_ACCESS_VIOLATION)) break;
            c->Rip += seen.skip;
            return EXCEPTION_CONTINUE_EXECUTION;
        case CatchEdge:
            if (code != (DWORD)EXCEPTION_ACCESS_VIOLATION || c->SegCs != 0x23) break;
            seen.rax = c->Rax; seen.rbx = c->Rbx; seen.rdx = c->Rdx;
            c->SegCs = 0x33;
            c->Rip = AT(up_compat_back);
            c->Rsp = seen.rsp;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    give_up("EXC=%llX:RIP=%016llX", code, c->Rip);
    return EXCEPTION_CONTINUE_SEARCH;
}

/** The exception that CatchSkip saw last. Windows reports a #GP as a privileged instruction, or as an access violation
 * whose address is all ones. */
static const char *kind_seen(void)
{
    if (!seen.n) return "NONE";
    if (seen.code == (DWORD)EXCEPTION_ILLEGAL_INSTRUCTION) return "UD";
    if (seen.code == (DWORD)EXCEPTION_PRIV_INSTRUCTION || (!seen.info[0] && seen.info[1] == ~(ULONG_PTR)0)) return "GP";
    return "OTHER";
}

/* ---- a second thread with debug registers ---- */
/* The threads wait for events. A thread that spins while the other one sleeps would leave a board without the forced exit
 * no exit at all, and its clock would stand: that is the case spin-sleep and must not be a part of any other. */
typedef struct Worker {
    void (*body)(void);
    HANDLE ready, go, done, leave;
} Worker;

static DWORD WINAPI worker_main(void *argument)
{
    Worker *w = argument;
    SetEvent(w->ready);
    WaitForSingleObject(w->go, INFINITE);
    w->body();
    SetEvent(w->done);
    WaitForSingleObject(w->leave, INFINITE);
    return 0;
}

static HANDLE new_event(void)
{
    const HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!event) give_up("EVENT=%llX:ERROR=%llX", 0, GetLastError());
    return event;
}

static void wait_for(HANDLE event)
{
    if (WaitForSingleObject(event, PATIENCE_MS) != WAIT_OBJECT_0) give_up("THREAD=%llX:ERROR=%llX", 0, GetLastError());
}

/** SetThreadContext of a suspended thread. @param c in: the debug registers to set, or NULL for all 0.
 * @param before if not NULL, the thread's debug registers until then. */
static void set_debug(HANDLE thread, const CONTEXT *c, CONTEXT *before)
{
    CONTEXT now, wanted;
    memset(&now, 0, sizeof now);
    memset(&wanted, 0, sizeof wanted);
    if (c) wanted = *c;
    now.ContextFlags = wanted.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    /* SuspendThread only asks for the suspension; GetThreadContext returns when it has happened. */
    if (SuspendThread(thread) == (DWORD)-1 || !GetThreadContext(thread, &now) || !SetThreadContext(thread, &wanted) ||
        ResumeThread(thread) == (DWORD)-1) give_up("CONTEXT=%llX:ERROR=%llX", 0, GetLastError());
    if (before) *before = now;
}

/** Run `body` in a new thread that has the debug registers of `c`. Its exceptions are caught as `kind`.
 * @param end the thread's debug registers when `body` had returned. */
static void run_with(const CONTEXT *c, void (*body)(void), unsigned kind, unsigned most, CONTEXT *end)
{
    Worker w = { body, new_event(), new_event(), new_event(), new_event() };
    DWORD id = 0;
    HANDLE thread = CreateThread(NULL, 0, worker_main, &w, 0, &id);
    if (!thread) give_up("CREATE=%llX:ERROR=%llX", 0, GetLastError());
    wait_for(w.ready);
    expect(id, kind, most);
    set_debug(thread, c, NULL);
    SetEvent(w.go);
    wait_for(w.done);
    set_debug(thread, NULL, end);
    SetEvent(w.leave);
    wait_for(thread);
    CloseHandle(thread);
    CloseHandle(w.ready);
    CloseHandle(w.go);
    CloseHandle(w.done);
    CloseHandle(w.leave);
}

/** Debug registers with one breakpoint: register `n`, `rw` 0 execute, 1 write, 3 read or write; `len` as in DR7. */
static CONTEXT breakpoint(unsigned n, const volatile void *at, unsigned rw, unsigned len)
{
    CONTEXT c;
    memset(&c, 0, sizeof c);
    (&c.Dr0)[n] = AT(at);
    c.Dr7 = (1ull << (2 * n)) | ((UINT64_)rw << (16 + 4 * n)) | ((UINT64_)len << (18 + 4 * n));
    return c;
}

/** 1 if the handler saw exactly the `n` addresses, each with bit `b` of DR6 as the only one of DR6_CAUSES. */
static int seen_exactly(const UINT64_ *at, unsigned n, unsigned b)
{
    int good = seen.n == n;
    for (unsigned i = 0; good && i < n; ++i)
        good = seen.rip[i] == at[i] && (seen.dr6[i] & DR6_CAUSES) == 1ull << b;
    return good;
}

/** Keep this thread on the processor it runs on: the time stamp counters of two processors need not agree in a VM.
 * @return the mask for SetThreadAffinityMask() that ends it. */
static DWORD_PTR stay(void)
{
    const DWORD_PTR before = SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)1 << GetCurrentProcessorNumber());
    if (!before) give_up("STAY=%llX:ERROR=%llX", 0, GetLastError());
    return before;
}

/** Repeat `batch` for 200 ms on one processor. The PM timer behind QPC wraps after 4.7 s, so never longer.
 * @param per_second batches in a second
 * @return TSC ticks in a microsecond */
static double calibrate(void (*batch)(void), double *per_second)
{
    LARGE_INTEGER hz, from, now;
    unsigned batches = 0;
    const DWORD_PTR anywhere = stay();
    QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&from);
    const UINT64_ tsc = __rdtsc();
    do {
        batch();
        ++batches;
        QueryPerformanceCounter(&now);
    } while (now.QuadPart - from.QuadPart < hz.QuadPart / 5);
    const double seconds = (double)(now.QuadPart - from.QuadPart) / (double)hz.QuadPart;
    const double rate = (double)(__rdtsc() - tsc) / seconds / 1e6;
    SetThreadAffinityMask(GetCurrentThread(), anywhere);
    *per_second = batches / seconds;
    return rate;
}

/* ---- the cases: each returns 1 for OK and writes its values ---- */
typedef struct Text { char at[768]; size_t n; } Text;

static void put(Text *t, const char *format, ...)
{
    va_list values;
    va_start(values, format);
    int n = vsnprintf(t->at + t->n, sizeof t->at - t->n, format, values);
    va_end(values);
    if (n < 0 || t->n + (size_t)n >= sizeof t->at) ExitProcess(2);
    t->n += (size_t)n;
}

static unsigned char *new_pages(void)
{
    unsigned char *page = VirtualAlloc(NULL, PAGE, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!page) give_up("ALLOC=%llX:ERROR=%llX", 0, GetLastError());
    return page;
}

/** A page with code_bytes that was never executed. Writing them makes it a page the board holds as data. */
static unsigned char *new_code(void)
{
    unsigned char *page = new_pages();
    memcpy(page, code_bytes, sizeof code_bytes);
    FlushInstructionCache(GetCurrentProcess(), page, sizeof code_bytes);
    return page;
}

static unsigned call_code(const void *code)
{
    return ((unsigned (*)(void))(ULONG_PTR)code)();
}

/** Write down where the next instruction is, before it is executed. */
static void announce(const void *at)
{
    emit("USERPROBE:%s:AT=%llX", current_case, AT(at));
}

/** Execute the `n` bytes of `code` once, from `page`, with RCX = `rcx` and RDX = `rdx`. kind_seen() tells what came. */
static const char *try_code(unsigned char *page, const unsigned char *code, unsigned n, void *rcx, UINT64_ rdx)
{
    memcpy(page, code, n);
    page[n] = 0xc3;
    FlushInstructionCache(GetCurrentProcess(), page, n + 1u);
    expect(GetCurrentThreadId(), CatchSkip, 1);
    seen.stop = AT(page);
    seen.skip = n;
    ((void (*)(void *, UINT64_))(ULONG_PTR)page)(rcx, rdx);
    return kind_seen();
}

/** The n-th address where a step over code_bytes at `code` traps. */
static UINT64_ step_at(const unsigned char *code, unsigned n)
{
    return n < sizeof code_steps ? AT(code) + code_steps[n] : seen.stop;
}

/** Single-step into `code`: a trap at each expected address and nowhere else. */
static int step_into(Text *t, const char *name, const unsigned char *code)
{
    announce(code);
    expect(GetCurrentThreadId(), CatchStep, TRAPS);
    up_step_jump(code, &seen.stop);
    int good = seen.n == STEPS;
    unsigned first_wrong = 0;
    while (first_wrong < seen.n && first_wrong < STEPS && seen.rip[first_wrong] == step_at(code, first_wrong)) ++first_wrong;
    good = good && first_wrong == STEPS;
    put(t, "%s=%u:%sDR6=%llX:", name, seen.n, name, seen.dr6[0]);
    if (!good) put(t, "%sAT=%u:SAW=%llX:WANTED=%llX:", name, first_wrong, seen.rip[first_wrong], step_at(code, first_wrong));
    return good;
}

/** Trap flag over a jump into a page never executed: one from VirtualAlloc, one of this image. */
static int case_step_new_page(Text *t, unsigned unused)
{
    (void)unused;
    const unsigned char *cold = cold_pages + COLD_MARGIN;
    PSAPI_WORKING_SET_EX_INFORMATION ws = { (void *)(ULONG_PTR)cold, { 0 } };
    unsigned char *page = new_code();
    int good = step_into(t, "NEW", page);
    (void)VirtualUnlock((void *)(ULONG_PTR)cold, 1); /* of a page that is not locked: takes it out of the working set */
    if (!K32QueryWorkingSetEx(GetCurrentProcess(), &ws, sizeof ws)) give_up("WS=%llX:ERROR=%llX", 0, GetLastError());
    good &= step_into(t, "IMAGE", cold);
    put(t, "TOUCHED=%u", (unsigned)ws.VirtualAttributes.Valid);
    good &= !ws.VirtualAttributes.Valid && call_code(page) == CODE_RESULT && call_code(cold) == CODE_RESULT;
    VirtualFree(page, 0, MEM_RELEASE);
    return good;
}

/* ---- ticks ---- */
#define TICKS_LEAST_SWITCHES_PER_S 5u
#define TICKS_LONGEST_RUN_MS 1000u
#define TICKS_LONGEST_GAP_MS 1000u
static unsigned ticks_seconds = 40;

/* KUSER_SHARED_DATA.InterruptTime, 100 ns units, which Windows moves on at its clock interrupts. A plain load: RDTSC in
 * the loop would be an exit of the board each time, the board raises due timers at every exit, and a board that cannot
 * end a computing guest's run would pass. */
#define SHARED_CLOCK (*(const volatile LONG64 *)0x7ffe0008ull)

#pragma warning(push)
#pragma warning(disable: 4324) /* the padding is wanted: no two processors write to one cache line */
typedef struct __declspec(align(64)) TickCpu {
    volatile LONG last;     /* the thread that wrote last, 1 or 2; 0: none yet */
    volatile LONG stop, capped;
    volatile LONG64 clock;  /* SHARED_CLOCK when one of the two last looked, and the largest step between two looks */
    LONG64 gap, end;
    UINT64_ most_rounds;    /* of both together: ends the run where the clock stands */
} TickCpu;
typedef struct __declspec(align(64)) TickThread {
    TickCpu *cpu;
    struct TickThread *other;
    LONG me;
    volatile UINT64_ rounds, work;
    UINT64_ *starts, ended; /* TSC each time this thread found that the other had run; TSC at its end */
    unsigned n, most;
} TickThread;
#pragma warning(pop)

static UINT64_ compute(UINT64_ x)
{
    for (unsigned i = 0; i < 2000; ++i) {
        x += 0x9e3779b97f4a7c15ull;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
        x ^= x >> 27;
    }
    return x;
}

static volatile UINT64_ ticks_seed = 1;
static void batch_compute(void) { for (unsigned i = 0; i < 1000; ++i) ticks_seed = compute(ticks_seed); }

static HANDLE ticks_go;
static volatile LONG ticks_ready;

/** Compute without a system call or an instruction that the board intercepts, except one RDTSC after each change.
 * It begins when every thread is there: a new thread first waits its turn in the loader of Windows, and until then its
 * partner would run alone. */
static DWORD WINAPI tick_main(void *argument)
{
    TickThread *t = argument;
    TickCpu *cpu = t->cpu;
    InterlockedIncrement(&ticks_ready);
    if (WaitForSingleObject(ticks_go, INFINITE) != WAIT_OBJECT_0) return 1;
    while (!cpu->stop) {
        t->work = compute(t->work);
        ++t->rounds;
        /* `before` first: if the other thread runs in between and moves the clock, the exchange fails. */
        const LONG64 before = cpu->clock, now = SHARED_CLOCK;
        if (now > before && InterlockedCompareExchange64(&cpu->clock, now, before) == before && before && now - before > cpu->gap)
            cpu->gap = now - before;
        if (cpu->last != t->me) {
            cpu->last = t->me;
            if (t->n < t->most) t->starts[t->n++] = __rdtsc();
        }
        if (now >= cpu->end) cpu->stop = 1;
        else if (t->rounds + t->other->rounds >= cpu->most_rounds) cpu->capped = cpu->stop = 1;
    }
    t->ended = __rdtsc();
    return 0;
}

/** Changes between the two threads and the longest run of one, from their stamps in order of time. */
static unsigned tick_switches(const TickThread *t, UINT64_ *longest, UINT64_ *whole)
{
    unsigned at[2] = { 0, 0 }, changes = 0;
    int owner = -1;
    UINT64_ begin = 0, start = 0;
    const UINT64_ end = t[0].ended > t[1].ended ? t[0].ended : t[1].ended;
    *longest = 0;
    while (at[0] < t[0].n || at[1] < t[1].n) {
        const int k = at[0] == t[0].n || (at[1] < t[1].n && t[1].starts[at[1]] < t[0].starts[at[0]]);
        const UINT64_ stamp = t[k].starts[at[k]++];
        if (k == owner) continue;
        if (owner < 0) begin = stamp;
        else {
            ++changes;
            if (stamp - start > *longest) *longest = stamp - start;
        }
        owner = k;
        start = stamp;
    }
    if (end - start > *longest) *longest = end - start;
    *whole = end - begin;
    return changes;
}

/* What NtQuerySystemInformation gives for each processor: class 8 and class 23. */
typedef struct { LONG64 idle, kernel, user, dpc, interrupt; ULONG interrupts, unused; } CpuTimes;
typedef struct { ULONG contexts, dpcs, dpc_rate, increment, dpc_bypass, apc_bypass; } CpuCounts;
typedef struct { CpuTimes times[64]; CpuCounts counts[64]; int have_times, have_counts; } CpuFacts;

static void read_cpus(CpuFacts *f)
{
    LONG (NTAPI *query)(ULONG, void *, ULONG, ULONG *) =
        (LONG (NTAPI *)(ULONG, void *, ULONG, ULONG *))(ULONG_PTR)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation");
    f->have_times = query && query(8, f->times, sizeof f->times, NULL) >= 0;
    f->have_counts = query && query(23, f->counts, sizeof f->counts, NULL) >= 0;
}

/** On every processor two threads of equal priority that only compute, all at the same time. They take turns only if
 * something interrupts the processor and Windows ends the quantum. KICKED is the growth of the processor's interrupt
 * count, CONTEXTS of its context switches; -1: Windows does not say. Which interrupt it was (the processor's own timer
 * or a message from another one) a program cannot see. LONGEST_GAP_US is the largest step of Windows' one shared clock
 * as this processor saw it, so a clock that jumped shows on all of them. CAPPED=1: the clock stood, and a count of
 * rounds ended the run. GOOD needs all of: enough switches, no run and no gap above its limit, at least as many
 * interrupts as switches are asked for, no CAPPED, and a run that lasted `--seconds` by the TSC, give or take a tenth. */
static int case_ticks(Text *t, unsigned unused)
{
    static TickCpu cpus[64];
    static TickThread threads[64][2];
    static CpuFacts before, after;
    static HANDLE handles[64][2];
    DWORD_PTR mask = 0, machine = 0;
    double batches;
    unsigned count = 0, good_cpus = 0;
    (void)unused;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &mask, &machine)) give_up("AFFINITY=%llX:ERROR=%llX", 0, GetLastError());

    const double tsc_per_us = calibrate(batch_compute, &batches);
    const unsigned most = ticks_seconds * 512u + 64u;
    ticks_go = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ticks_go) give_up("EVENT=%llX:ERROR=%llX", 0, GetLastError());
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); /* to start them all and to wake at the end */
    for (unsigned k = 0; k < 64; ++k) {
        if (!(mask >> k & 1)) continue;
        ++count;
        memset(&cpus[k], 0, sizeof cpus[k]);
        cpus[k].most_rounds = (UINT64_)(2.0 * ticks_seconds * batches * 1000);
        for (unsigned i = 0; i < 2; ++i) {
            TickThread *w = &threads[k][i];
            memset(w, 0, sizeof *w);
            w->cpu = &cpus[k];
            w->other = &threads[k][1 - i];
            w->me = (LONG)i + 1;
            w->work = ticks_seed + i;
            w->most = most;
            w->starts = VirtualAlloc(NULL, most * sizeof *w->starts, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!w->starts) give_up("ALLOC=%llX:ERROR=%llX", k, GetLastError());
            memset(w->starts, 0xff, most * sizeof *w->starts); /* no page faults during the run */
            handles[k][i] = CreateThread(NULL, 0, tick_main, w, CREATE_SUSPENDED, NULL);
            if (!handles[k][i] || !SetThreadAffinityMask(handles[k][i], (DWORD_PTR)1 << k) || !SetThreadPriorityBoost(handles[k][i], TRUE) ||
                ResumeThread(handles[k][i]) == (DWORD)-1) give_up("CREATE=%llX:ERROR=%llX", k, GetLastError());
        }
    }
    for (UINT64_ start = GetTickCount64(); ticks_ready != (LONG)(2 * count); Sleep(1))
        if (GetTickCount64() - start > PATIENCE_MS) give_up("READY=%llX:OF=%llX", (UINT64_)ticks_ready, 2 * count);
    read_cpus(&before);
    for (unsigned k = 0; k < 64; ++k) cpus[k].end = SHARED_CLOCK + ticks_seconds * 10000000ll;
    SetEvent(ticks_go);
    for (unsigned k = 0; k < 64; ++k)
        for (unsigned i = 0; i < 2; ++i)
            if (handles[k][i] && WaitForSingleObject(handles[k][i], ticks_seconds * 8000u + PATIENCE_MS) != WAIT_OBJECT_0)
                give_up("JOIN=%llX:ERROR=%llX", k, GetLastError());
    read_cpus(&after);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);

    for (unsigned k = 0; k < 64; ++k) {
        if (!handles[k][0]) continue;
        UINT64_ longest, whole, cpu_ms[2];
        const unsigned changes = tick_switches(threads[k], &longest, &whole);
        for (unsigned i = 0; i < 2; ++i) {
            FILETIME made, ended, kernel, user;
            if (!GetThreadTimes(handles[k][i], &made, &ended, &kernel, &user)) give_up("TIMES=%llX:ERROR=%llX", k, GetLastError());
            cpu_ms[i] = (((UINT64_)user.dwHighDateTime << 32 | user.dwLowDateTime) +
                         ((UINT64_)kernel.dwHighDateTime << 32 | kernel.dwLowDateTime)) / 10000;
            CloseHandle(handles[k][i]);
            handles[k][i] = NULL;
            VirtualFree(threads[k][i].starts, 0, MEM_RELEASE);
        }
        const double whole_us = (double)whole / tsc_per_us, longest_us = (double)longest / tsc_per_us;
        const LONG64 kicked = before.have_times && after.have_times ? (LONG64)(after.times[k].interrupts - before.times[k].interrupts) : -1;
        const double least = TICKS_LEAST_SWITCHES_PER_S * whole_us / 1e6;
        const int good = changes >= least && kicked >= least && longest_us <= TICKS_LONGEST_RUN_MS * 1000.0 &&
                         cpus[k].gap <= TICKS_LONGEST_GAP_MS * 10000ll && !cpus[k].capped &&
                         whole_us >= ticks_seconds * 0.9e6 && whole_us <= ticks_seconds * 1.1e6;
        good_cpus += (unsigned)good;
        emit("USERPROBE:ticks:CPU=%u:SWITCHES=%u:LONGEST_GAP_US=%lld:LONGEST_RUN_US=%.0f:CPUTIME_MS=%llu,%llu:MS=%.0f:KICKED=%lld:"
             "CONTEXTS=%lld:DPCS=%lld:CAPPED=%ld:GOOD=%d", k, changes, cpus[k].gap / 10, longest_us, cpu_ms[0], cpu_ms[1], whole_us / 1000, kicked,
             before.have_counts && after.have_counts ? (LONG64)(after.counts[k].contexts - before.counts[k].contexts) : -1,
             before.have_counts && after.have_counts ? (LONG64)(after.counts[k].dpcs - before.counts[k].dpcs) : -1, cpus[k].capped, good);
    }
    put(t, "CPUS=%u:GOOD=%u:SECONDS=%u:LEAST_SWITCHES_PER_S=%u:LONGEST_RUN_MS=%u:LONGEST_GAP_MS=%u", count, good_cpus, ticks_seconds,
        TICKS_LEAST_SWITCHES_PER_S, TICKS_LONGEST_RUN_MS, TICKS_LONGEST_GAP_MS);
    return count && good_cpus == count;
}

/* ---- spin-sleep ---- */
#define SPIN_LIMIT_MS 1000u
#define SPIN_SECONDS 5u
#define SPIN_LEAST_ROUNDS 20000000ull /* if another program ran during the calibration, its turns made the rounds look slow */
static HANDLE spin_running;
static volatile LONG spin_stop;
static volatile UINT64_ spin_rounds;
static UINT64_ spin_most;

static void batch_switch(void) { for (unsigned i = 0; i < 1000; ++i) SwitchToThread(); }

static DWORD WINAPI spin_main(void *unused)
{
    (void)unused;
    SetEvent(spin_running);
    while (!spin_stop && spin_rounds < spin_most) {
        SwitchToThread();
        ++spin_rounds;
    }
    return 0;
}

/** One processor: this thread sleeps for 1 ms while another one gives its turn away in a loop. The sleep ends only by a
 * clock interrupt, and nothing in that loop leaves a guest. A board that raises a due timer at an exit only never ends
 * the sleep. The loop has a bound of rounds, so the case ends by itself: then the processor idles, which is
 * an exit. OK: the sleep ended within the limit and before the bound. ROUNDS = OF: only the bound ended it. With several
 * processors another one can bring the clock interrupt, so WRONG is certain on a board with one processor only. */
static int case_spin_sleep(Text *t, unsigned unused)
{
    double batches;
    (void)unused;
    const DWORD_PTR anywhere = stay();
    const double tsc_per_us = calibrate(batch_switch, &batches);
    spin_most = (UINT64_)(SPIN_SECONDS * batches * 1000);
    if (spin_most < SPIN_LEAST_ROUNDS) spin_most = SPIN_LEAST_ROUNDS;
    spin_rounds = 0;
    spin_stop = 0;
    spin_running = new_event();
    HANDLE thread = CreateThread(NULL, 0, spin_main, NULL, CREATE_SUSPENDED, NULL);
    if (!thread || !SetThreadAffinityMask(thread, (DWORD_PTR)1 << GetCurrentProcessorNumber()) || ResumeThread(thread) == (DWORD)-1)
        give_up("CREATE=%llX:ERROR=%llX", 0, GetLastError());
    wait_for(spin_running);
    const UINT64_ before = __rdtsc();
    Sleep(1);
    const double slept_us = (double)(__rdtsc() - before) / tsc_per_us;
    const UINT64_ rounds_then = spin_rounds;
    spin_stop = 1;
    wait_for(thread);
    CloseHandle(thread);
    CloseHandle(spin_running);
    SetThreadAffinityMask(GetCurrentThread(), anywhere);
    put(t, "SLEPT_US=%.0f:LIMIT_US=%u:ROUNDS=%llu:OF=%llu", slept_us, SPIN_LIMIT_MS * 1000u, rounds_then, spin_most);
    return slept_us <= SPIN_LIMIT_MS * 1000.0 && rounds_then < spin_most;
}

/** Trap flag over a store to a page that was executed; the page must then still run. */
static int case_step_write_code(Text *t, unsigned unused)
{
    (void)unused;
    unsigned char *page = new_code();
    volatile unsigned *word = (volatile unsigned *)(page + PAGE / 2);
    const unsigned before = call_code(page);
    announce(up_step_store_at);
    expect(GetCurrentThreadId(), CatchStep, TRAPS);
    seen.stop = AT(up_step_stored);
    up_step_store((void *)(ULONG_PTR)word, 0xa5a5a5a5u);
    const unsigned stored = *word, after = call_code(page);
    put(t, "N=%u:DR6=%llX:STORED=%X", seen.n, seen.dr6[0], stored);
    VirtualFree(page, 0, MEM_RELEASE);
    return seen.n == 1 && seen.rip[0] == AT(up_step_stored) && stored == 0xa5a5a5a5u && before == CODE_RESULT && after == CODE_RESULT;
}

#define ROUNDS 72u
static volatile unsigned rounds;

/** System calls, and waits that take the thread off its processor and back. */
static void body_system_calls(void)
{
    for (rounds = 0; rounds < ROUNDS; ++rounds) {
        if (rounds % 8) SwitchToThread();
        else Sleep(1);
    }
}

/** DR7 = `bits` with no breakpoint enabled: the bits must still be there after system calls and waits. */
static int case_dr7(Text *t, unsigned bits)
{
    CONTEXT c, end;
    memset(&c, 0, sizeof c);
    c.Dr7 = bits;
    run_with(&c, body_system_calls, CatchNone, 0, &end);
    put(t, "DR7=%llX:ROUNDS=%u:DEBUGCTL=%llX:TO=%llX:FROM=%llX", end.Dr7, rounds, end.DebugControl, end.LastBranchToRip,
        end.LastBranchFromRip);
    return (end.Dr7 & 0x3ff) == bits && rounds == ROUNDS;
}

static unsigned char *step_page;
static void body_step(void) { up_step_jump(step_page, &seen.stop); }

/** Trap flag with DR7 = 300h into a page never executed. With BTF a processor traps at branches only (APM vol. 2
 * p. 874): at the start of the page and at the return, N=2. A board without that filter traps at every instruction, N=5,
 * which is a listed limit and not WRONG. Any other number is a lost step. */
static int case_dr7_300_step(Text *t, unsigned unused)
{
    CONTEXT c, end;
    unsigned next = 0;
    int in_order = 1;
    (void)unused;
    memset(&c, 0, sizeof c);
    c.Dr7 = 0x300;
    step_page = new_code();
    announce(step_page);
    run_with(&c, body_step, CatchStep, TRAPS, &end);
    for (unsigned i = 0; i < seen.n && i < TRAPS; ++i) {
        while (next < STEPS && step_at(step_page, next) != seen.rip[i]) ++next;
        in_order = in_order && next < STEPS;
        ++next;
    }
    int good = (seen.n == 2 || seen.n == STEPS) && in_order && seen.rip[0] == AT(step_page) && seen.rip[seen.n - 1] == seen.stop &&
               (seen.dr6[0] & DR6_BS) && (end.Dr7 & 0x3ff) == 0x300;
    put(t, "N=%u:DR6=%llX:DR7=%llX", seen.n, seen.dr6[0], end.Dr7);
    VirtualFree(step_page, 0, MEM_RELEASE);
    return good;
}

/** The two-byte instruction 0Fh `opcode` in 32-bit code whose last byte is at FFFFFFFFh: A2h CPUID, 31h RDTSC. It must
 * complete. The fetch behind it finds no page, at 0 or at 1_0000_0000h: RIP tells which. Windows lets a 64-bit
 * program map that page, and its selector 23h is 32-bit code. */
static int case_edge(Text *t, unsigned opcode)
{
    unsigned char *const top = (unsigned char *)0xffff0000ull;
    const SIZE_T stack_bytes = 0x40000;
    unsigned char *stack = NULL;
    int id[4];
    /* The 64 KiB behind it are reserved too, so that nothing can be there. */
    if (VirtualAlloc(top, 0x20000, MEM_RESERVE, PAGE_NOACCESS) != top || !VirtualAlloc(top, 0x10000, MEM_COMMIT, PAGE_EXECUTE_READWRITE))
        give_up("ALLOC=%llX:ERROR=%llX", AT(top), GetLastError());
    for (UINT64_ at = 0x10000000; !stack && at < 0x70000000; at += 0x100000)
        stack = VirtualAlloc((void *)at, stack_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!stack) give_up("STACK=%llX:ERROR=%llX", 0, GetLastError());
    top[0xfffe] = 0x0f;
    top[0xffff] = (unsigned char)opcode;
    FlushInstructionCache(GetCurrentProcess(), top, 0x10000);
    __cpuid(id, 0);
    expect(GetCurrentThreadId(), CatchEdge, 1);
    const DWORD_PTR anywhere = stay();
    const UINT64_ before = __rdtsc();
    up_compat(0xfffffffeu, stack + stack_bytes - 0x100, &seen.rsp);
    const UINT64_ after = __rdtsc(), read = seen.rdx << 32 | (unsigned)seen.rax;
    SetThreadAffinityMask(GetCurrentThread(), anywhere);
    const int completed = opcode == 0xa2 ? (unsigned)seen.rax == (unsigned)id[0] && (unsigned)seen.rbx == (unsigned)id[1]
                                         : before <= read && read <= after;
    put(t, "N=%u:RIP=%llX:COMPLETED=%d", seen.n, seen.rip[0], completed);
    VirtualFree(stack, 0, MEM_RELEASE);
    VirtualFree(top, 0, MEM_RELEASE);
    return seen.n == 1 && completed && (seen.rip[0] == 0 || seen.rip[0] == 0x100000000ull);
}

/** UD2 directly behind MOV SS. It stops the board only if the delivery also meets a page the board has to change,
 * which a program cannot arrange: OK says that it did not happen in these rounds. */
static int case_ss_ud2(Text *t, unsigned times)
{
    expect(GetCurrentThreadId(), CatchSkip, times);
    seen.stop = AT(up_ud2_at);
    seen.skip = 2;
    for (unsigned i = 0; i < times; ++i) up_ss_ud2();
    put(t, "N=%u:OF=%u:LAST=%s", seen.n, times, kind_seen());
    return seen.n == times && seen.code == (DWORD)EXCEPTION_ILLEGAL_INSTRUCTION;
}

/** Instructions that a program may not execute and whose exit the board refuses or answers for the kernel: each must
 * be an exception of the program. CAUGHT and OF have one bit for each, in the order of the table. The fault for the
 * privilege level comes before the intercept (APM vol. 2 Table 15-7, pp. 998-1000; IN and OUT: IOPL and the TSS bitmap,
 * p. 1001), so it does not depend on a hypervisor below that keeps to the manual. RDPMC faults only while CR4.PCE = 0
 * (vol. 3 p. 1767), which is Windows' choice. IN and OUT use port 80h: a hypervisor may open a port of its own to
 * programs, as VMware does. KINDS has U for #UD, G for #GP, N for none; it is reported and not judged, because which of
 * the two comes also depends on what the processor offers. */
static int case_privileged(Text *t, unsigned unused)
{
    static const struct { unsigned char n, code[5]; } insns[] = {
        { 2, { 0x0f, 0x33 } },                   /* RDPMC */
        { 3, { 0x0f, 0x01, 0xfe } },             /* INVLPGB */
        { 3, { 0x0f, 0x01, 0xff } },             /* TLBSYNC */
        { 5, { 0x66, 0x0f, 0x38, 0x82, 0x01 } }, /* INVPCID RAX, [RCX] */
        { 2, { 0x0f, 0x08 } },                   /* INVD */
        { 2, { 0x0f, 0x09 } },                   /* WBINVD */
        { 1, { 0xf4 } },                         /* HLT */
        { 3, { 0x0f, 0x23, 0xf8 } },             /* MOV DR7, RAX */
        { 3, { 0x0f, 0x21, 0xf8 } },             /* MOV RAX, DR7 */
        { 1, { 0xec } },                         /* IN AL, DX */
        { 1, { 0xee } },                         /* OUT DX, AL */
    };
    static UINT64_ operand[2];
    unsigned char *page = new_pages();
    unsigned caught = 0;
    char kinds[ARRAYSIZE(insns) + 1] = { 0 };
    (void)unused;
    for (unsigned i = 0; i < ARRAYSIZE(insns); ++i) {
        kinds[i] = try_code(page, insns[i].code, insns[i].n, operand, 0x80)[0];
        caught |= seen.n << i;
    }
    VirtualFree(page, 0, MEM_RELEASE);
    put(t, "CAUGHT=%X:OF=%X:KINDS=%s", caught, (1u << ARRAYSIZE(insns)) - 1, kinds);
    return caught == (1u << ARRAYSIZE(insns)) - 1;
}

/** The SVM instructions at CPL 3. OK: each gives the exception of a processor whose SVM is off (EFER.SVME = 0) and that
 * offers what CPUID shows here. That is #UD for VMRUN, VMLOAD, VMSAVE, CLGI and INVLPGA (APM vol. 3 pp. 1836, 1830, 1838,
 * 1708, 1722). STGI and SKINIT are #UD only if SKINIT (Fn8000_0001_ECX[12]) and SVM-Lock (Fn8000_000A_EDX[2]) are both
 * absent, else #GP for the privilege level (pp. 1809, 1802; bits: 1975, 1988). With SVME = 1 all seven are #GP. A guest
 * runs with SVME = 1 in the processor (vol. 2 p. 989), and #GP comes before the intercept (p. 999), so any hypervisor
 * that uses SVM can give itself away here, the board and the one below a control alike. VMMCALL is the case vmmcall. */
static int case_svm_cpl3(Text *t, unsigned unused)
{
    static const struct { const char *name; unsigned char last; } insns[] = { /* 0Fh 01h `last` */
        { "VMRUN", 0xd8 }, { "VMLOAD", 0xda }, { "VMSAVE", 0xdb }, { "CLGI", 0xdd }, { "INVLPGA", 0xdf }, { "STGI", 0xdc }, { "SKINIT", 0xde },
    };
    int id[4], lock[4] = { 0 }, good = 1;
    unsigned char *page = new_pages();
    (void)unused;
    __cpuid(id, 0x80000001);
    if (id[2] & 1 << 2) __cpuid(lock, 0x8000000a); /* reserved without the SVM bit */
    const char *offered = id[2] & 1 << 12 || lock[3] & 1 << 2 ? "GP" : "UD";
    for (unsigned i = 0; i < ARRAYSIZE(insns); ++i) {
        const unsigned char code[] = { 0x0f, 0x01, insns[i].last };
        const char *kind = try_code(page, code, sizeof code, NULL, 0);
        put(t, "%s=%s:", insns[i].name, kind);
        good &= !strcmp(kind, i < 5 ? "UD" : offered);
    }
    VirtualFree(page, 0, MEM_RELEASE);
    put(t, "WANTED=UD,UD,UD,UD,UD,%s,%s", offered, offered);
    return good;
}

/** What CPUID tells a program about a hypervisor and about SVM. Always OK: a list of what gives the board away, to be
 * compared between the arms. HV is Fn0000_0001_ECX[31] (APM vol. 3 p. 1956), SVM and SKINIT are Fn8000_0001_ECX[2] and
 * [12] (p. 1975); Fn4000_00xx is left to hypervisors (p. 1972), Fn8000_000A has the SVM features (p. 1986). */
static int case_cpuid_hv(Text *t, unsigned unused)
{
    static const unsigned leaves[] = { 0x40000000, 0x40000001, 0x40000002, 0x40000003, 0x40000004, 0x40000005, 0x8000000a };
    int basic[4], extended[4], id[4];
    (void)unused;
    __cpuid(basic, 1);
    __cpuid(extended, 0x80000001);
    put(t, "HV=%u:SVM=%d:SKINIT=%d", (unsigned)basic[2] >> 31, extended[2] >> 2 & 1, extended[2] >> 12 & 1);
    for (unsigned i = 0; i < ARRAYSIZE(leaves); ++i) {
        __cpuidex(id, (int)leaves[i], 0);
        put(t, ":L%08X=%08X,%08X,%08X,%08X", leaves[i], id[0], id[1], id[2], id[3]);
    }
    return 1;
}

/** VMMCALL with registers that are no call of a known interface. Always OK: it reports what a program sees and has no
 * expectation. The intercept comes before the exceptions, so a hypervisor decides whether a program may execute it; not
 * intercepted, or with SVM off, it is #UD (APM vol. 2 pp. 984, 999, 1015; vol. 3 p. 1831). CAUGHT=1: it faulted, EXC is
 * the exception as Windows names it. CHANGED has a bit for each general register that is different behind it. */
static int case_vmmcall(Text *t, unsigned unused)
{
    UINT64_ before[16], after[16];
    unsigned changed = 0;
    (void)unused;
    for (unsigned i = 0; i < 16; ++i) before[i] = after[i] = 0x1021324354657687ull * (i + 1);
    expect(GetCurrentThreadId(), CatchSkip, 1);
    seen.stop = AT(up_vmmcall_at);
    seen.skip = 3;
    up_vmmcall(after);
    for (unsigned i = 0; i < 16; ++i) changed |= (unsigned)(after[i] != before[i]) << i;
    put(t, "CAUGHT=%u:EXC=%lX:CHANGED=%X:RAX=%llX", seen.n, seen.code, changed, after[0]);
    return 1;
}

static volatile unsigned results;
static void body_insn(void) { results = up_insn() + up_insn() + up_insn(); }

/** DR0: a breakpoint on an instruction that runs three times. */
static int case_bp_exec(Text *t, unsigned unused)
{
    const UINT64_ at[] = { AT(up_insn_at), AT(up_insn_at), AT(up_insn_at) };
    const CONTEXT c = breakpoint(0, up_insn_at, 0, 0);
    CONTEXT end;
    (void)unused;
    run_with(&c, body_insn, CatchInsnBreak, TRAPS, &end);
    put(t, "N=%u:DR6=%llX:RIP=%llX:SITE=%llX:DR7=%llX", seen.n, seen.dr6[0], seen.rip[0], at[0], end.Dr7);
    return seen_exactly(at, 3, 0) && results == 9;
}

__declspec(align(8)) static volatile unsigned watched[2];
static void body_data(void) { results = up_data(watched); }

/** DR1, write: two of the four accesses of up_data. DR2, read or write: all four. */
static int case_bp_data(Text *t, unsigned rw)
{
    const UINT64_ all[] = { AT(up_data_read1), AT(up_data_write1), AT(up_data_read2), AT(up_data_write2) };
    const UINT64_ writes[] = { AT(up_data_write1), AT(up_data_write2) };
    const unsigned n = rw == 1 ? 1 : 2;
    const CONTEXT c = breakpoint(n, watched, rw, 3);
    CONTEXT end;
    watched[0] = 0;
    run_with(&c, body_data, CatchDataBreak, TRAPS, &end);
    put(t, "N=%u:DR6=%llX:RIP=%llX:FIRST=%llX:DR7=%llX", seen.n, seen.dr6[0], seen.rip[0], rw == 1 ? writes[0] : all[0], end.Dr7);
    return (rw == 1 ? seen_exactly(writes, 2, n) : seen_exactly(all, 4, n)) && results == 5 && watched[0] == 7;
}

__declspec(align(8)) static volatile UINT64_ filled;
static HANDLE pipe_read;
static unsigned during;
static UINT64_ from_pipe;

static void body_syscall(void)
{
    DWORD n = 0;
    if (!ReadFile(pipe_read, (void *)&filled, sizeof filled, &n, NULL) || n != sizeof filled) give_up("READ=%llX:ERROR=%llX", n, GetLastError());
    during = seen.n;
    from_pipe = filled;
    up_store(&filled, 2);
}

/** DR3, write, on a buffer that ReadFile fills. Windows takes the program's breakpoints out of the processor while the
 * kernel runs, so the system call reports nothing (DURING=0); the program's own store behind it reports once. */
static int case_bp_syscall(Text *t, unsigned unused)
{
    static const UINT64_ sent = 0x1122334455667788ull;
    const UINT64_ at[] = { AT(up_store_after) };
    const CONTEXT c = breakpoint(3, &filled, 1, 2);
    CONTEXT end;
    HANDLE pipe_write;
    DWORD n = 0;
    (void)unused;
    if (!CreatePipe(&pipe_read, &pipe_write, NULL, 0) || !WriteFile(pipe_write, &sent, sizeof sent, &n, NULL)) give_up("PIPE=%llX:ERROR=%llX", n, GetLastError());
    filled = 0;
    run_with(&c, body_syscall, CatchDataBreak, TRAPS, &end);
    CloseHandle(pipe_read);
    CloseHandle(pipe_write);
    put(t, "DURING=%u:N=%u:DR6=%llX:RIP=%llX:SITE=%llX:DR7=%llX", during, seen.n, seen.dr6[0], seen.rip[0], at[0], end.Dr7);
    return during == 0 && seen_exactly(at, 1, 3) && from_pipe == sent && filled == 2;
}

/* ---- disk-write, disk-read ---- */
/* One file beside the program. disk-write fills it with one pattern, writes another one over it in the ways of disk_ways[],
 * reads it back and leaves it. disk-read, in a later start of the machine, reads it again and removes it. Every sector names
 * its offset in the file and the run, and all its other bytes follow from the two. The first pattern has the run ~N, so a
 * write that never reached the drive leaves a sector that says so. All reads are unbuffered: they ask the drive.
 *
 * A write that runs too long must not be covered by the next one. So each area is written from its end to its front, a guard
 * lies behind it that only the first pattern writes, and in memory foreign bytes lie behind what is written. */
#define DISK_FILE "userprobe-disk.bin"
#define DISK_UNIT 512u
#define DISK_MIB (1u << 20)
#define DISK_FILE_MIB 42u  /* the areas of disk_ways[], each with its guard */
#define DISK_GUARD_MIB 1u
#define DISK_BEHIND 65536u /* foreign bytes in memory behind each write */
#define DISK_SPARE_MIB 256u /* must stay free beside the file */
static UINT64_ disk_run = 1;
static char disk_path[MAX_PATH];

/* Five ways of calling Windows. Which commands Windows makes of them, a program does not see. 64 KiB is the board's buffer
 * for the drive (AHCI_BOUNCE_BYTES in firmware/stock_ahci.h). */
enum { DiskLarge, DiskSector, DiskThrough, DiskBuffered, DiskAcross };
static const struct { const char *name; unsigned mib; DWORD flags; } disk_ways[] = {
    { "large", 16, FILE_FLAG_NO_BUFFERING },                              /* 1 MiB each */
    { "sector", 1, FILE_FLAG_NO_BUFFERING },                              /* one sector each */
    { "through", 4, FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH },   /* 16 KiB each */
    { "buffered", 8, 0 },                                                 /* odd lengths, then FlushFileBuffers */
    { "across", 8, FILE_FLAG_NO_BUFFERING },                              /* a sector more or less than a multiple of 64 KiB */
};

static UINT64_ disk_mix(UINT64_ x)
{
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

/** What the file has at `at` and behind in run `run`. `at` and `bytes` are multiples of DISK_UNIT. */
static void disk_pattern(unsigned char *to, UINT64_ at, UINT64_ bytes, UINT64_ run)
{
    UINT64_ *const word = (UINT64_ *)to;
    const UINT64_ key = disk_mix(run);
    for (UINT64_ i = 0; i < bytes / 8; ++i, at += 8)
        word[i] = at % DISK_UNIT == 0 ? at : at % DISK_UNIT == 8 ? run : disk_mix(at + key);
}

/** The area that `at` lies in or whose guard it lies in. */
static unsigned disk_area(UINT64_ at, int *guard)
{
    unsigned way = 0;
    UINT64_ end = (UINT64_)disk_ways[0].mib * DISK_MIB;
    for (; at >= end + DISK_GUARD_MIB * DISK_MIB; end += (UINT64_)(DISK_GUARD_MIB + disk_ways[way].mib) * DISK_MIB) ++way;
    *guard = at >= end;
    return way;
}

/** The run that the guards name: neither N nor ~N, because N is below 10^18. */
static UINT64_ disk_guard_run(void)
{
    return disk_run | 1ull << 63;
}

static unsigned char *disk_memory(SIZE_T bytes)
{
    unsigned char *memory = VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!memory) give_up("ALLOC=%llX:ERROR=%llX", bytes, GetLastError());
    return memory;
}

static HANDLE disk_open(DWORD disposition, DWORD flags)
{
    return CreateFileA(disk_path, GENERIC_READ | GENERIC_WRITE, 0, NULL, disposition, flags, NULL);
}

/** Write at most 1 MiB, from memory at the same place in its page as in the file. */
static void disk_put(HANDLE file, const unsigned char *from, UINT64_ at, DWORD bytes)
{
    static unsigned char *memory;
    OVERLAPPED where;
    DWORD done = 0;
    if (!memory) memory = disk_memory(PAGE + DISK_MIB + DISK_BEHIND);
    unsigned char *const out = memory + at % PAGE;
    memcpy(out, from, bytes);
    memset(out + bytes, 0xe5, DISK_BEHIND);
    memset(&where, 0, sizeof where);
    where.Offset = (DWORD)at;
    if (!WriteFile(file, out, bytes, &done, &where) || done != bytes) give_up("WRITE=%llX:ERROR=%llX", at, GetLastError());
}

/** Set disk_path, and write down what Windows says about the drive without administrator rights. DRIVE is the size of the
 * whole drive in bytes, 0 if Windows does not tell this user (DRIVEERROR); IOCTL_DISK_GET_LENGTH_INFO would need a handle
 * that may read the drive. CACHE is WRITE_CACHE_TYPE and WRITE_CACHE_ENABLE of winioctl.h, 0,0 if not told.
 * @return bytes in a sector */
static DWORD disk_describe(Text *t, UINT64_ *free_mib)
{
    char root[] = "C:\\", name[40];
    DWORD per_cluster, sector, a, b, got, error = 0;
    ULARGE_INTEGER unused_bytes = { 0 }, volume = { 0 };
    STORAGE_DEVICE_NUMBER number = { 0 };
    union { DISK_GEOMETRY_EX geometry; unsigned char room[1024]; } drive;
    STORAGE_PROPERTY_QUERY query;
    STORAGE_WRITE_CACHE_PROPERTY cache;
    const DWORD n = GetModuleFileNameA(NULL, disk_path, sizeof disk_path);
    char *const end = n && n < sizeof disk_path ? strrchr(disk_path, '\\') : NULL;
    if (!end || disk_path[1] != ':' || (SIZE_T)(end + 1 - disk_path) + sizeof DISK_FILE > sizeof disk_path) give_up("PATH=%llX:ERROR=%llX", n, GetLastError());
    strcpy(end + 1, DISK_FILE);
    root[0] = disk_path[0];
    if (!GetDiskFreeSpaceA(root, &per_cluster, &sector, &a, &b) || !GetDiskFreeSpaceExA(root, &unused_bytes, &volume, NULL) || sector % DISK_UNIT ||
        sector > PAGE) give_up("VOLUME=%llX:ERROR=%llX", sector, GetLastError());
    *free_mib = unused_bytes.QuadPart / DISK_MIB;

    memset(&drive, 0, sizeof drive);
    memset(&cache, 0, sizeof cache);
    snprintf(name, sizeof name, "\\\\.\\%c:", root[0]);
    HANDLE h = CreateFileA(name, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE || !DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &number, sizeof number, &got, NULL)) error = GetLastError();
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!error) {
        snprintf(name, sizeof name, "\\\\.\\PhysicalDrive%lu", number.DeviceNumber);
        h = CreateFileA(name, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE || !DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &drive, sizeof drive, &got, NULL)) error = GetLastError();
        memset(&query, 0, sizeof query);
        query.PropertyId = StorageDeviceWriteCacheProperty;
        query.QueryType = PropertyStandardQuery;
        if (h != INVALID_HANDLE_VALUE) {
            if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query, &cache, sizeof cache, &got, NULL)) memset(&cache, 0, sizeof cache);
            CloseHandle(h);
        }
    }
    put(t, "RUN=%llu:SECTOR=%lu:VOLUME=%llu:DRIVE=%llu:DRIVEERROR=%lu:CACHE=%d,%d:", disk_run, sector, volume.QuadPart,
        error ? 0ull : (UINT64_)drive.geometry.DiskSize.QuadPart, error, (int)cache.WriteCacheType, (int)cache.WriteCacheEnabled);
    return sector;
}

/** Read the whole file unbuffered and compare every byte. A sector that is not right is one of: PAST, it lies in a guard;
 * LOST, it still has the first pattern; MOVED, it is right for another offset; OLD, it is right for another run; BROKEN, it
 * is none of these; UNREAD, the read failed or the file ends before it. WAY is the area, also for its guard.
 * @return 1 if there is none and the file has the right size. */
static int disk_compare(Text *t, HANDLE file)
{
    unsigned char *const got = disk_memory(DISK_MIB), *const want = disk_memory(DISK_MIB);
    UINT64_ past = 0, lost = 0, moved = 0, old = 0, broken = 0, unread = 0, first = ~0ull, names_at = 0, names_run = 0;
    int guard;
    LARGE_INTEGER size;
    DWORD error = 0;
    if (!GetFileSizeEx(file, &size)) give_up("SIZE=%llX:ERROR=%llX", 0, GetLastError());
    for (UINT64_ at = 0; at < (UINT64_)DISK_FILE_MIB * DISK_MIB; at += DISK_MIB) {
        OVERLAPPED where;
        DWORD done = 0;
        memset(&where, 0, sizeof where);
        where.Offset = (DWORD)at;
        memset(got, 0, DISK_MIB);
        if (!ReadFile(file, got, DISK_MIB, &done, &where)) { if (!error) error = GetLastError(); done = 0; }
        (void)disk_area(at, &guard);
        disk_pattern(want, at, DISK_MIB, guard ? disk_guard_run() : disk_run);
        for (DWORD i = 0; i < DISK_MIB; i += DISK_UNIT) {
            const UINT64_ *const says = (const UINT64_ *)(got + i);
            unsigned char other[DISK_UNIT];
            if (i + DISK_UNIT <= done && !memcmp(got + i, want + i, DISK_UNIT)) continue;
            if (first == ~0ull) { first = at + i; names_at = says[0]; names_run = says[1]; }
            if (i + DISK_UNIT > done) { ++unread; continue; }
            if (guard) { ++past; continue; }
            disk_pattern(other, says[0] - says[0] % DISK_UNIT, DISK_UNIT, says[1]);
            if (memcmp(other, says, DISK_UNIT)) ++broken;
            else if (says[1] == disk_run) ++moved;
            else if (says[1] == ~disk_run) ++lost;
            else ++old;
        }
    }
    VirtualFree(got, 0, MEM_RELEASE);
    VirtualFree(want, 0, MEM_RELEASE);
    put(t, "BYTES=%lld:LOST=%llu:MOVED=%llu:OLD=%llu:BROKEN=%llu:UNREAD=%llu:PAST=%llu", size.QuadPart, lost, moved, old, broken, unread, past);
    if (first != ~0ull)
        put(t, ":FIRST=%llu:WAY=%s:NAMES=%llu,%llu:ERROR=%lu", first, disk_ways[disk_area(first, &guard)].name, names_at, names_run, error);
    return first == ~0ull && size.QuadPart == (LONGLONG)DISK_FILE_MIB * DISK_MIB;
}

/** Write one area of the file, whose bytes are in `from`, in its way and from its end to its front. */
static void disk_write_part(HANDLE file, unsigned way, const unsigned char *from, UINT64_ start, DWORD sector)
{
    for (DWORD at = disk_ways[way].mib * DISK_MIB, i = 0, n; at; ++i) {
        n = way == DiskLarge ? DISK_MIB : way == DiskSector ? sector : way == DiskThrough ? 16384u
            : way == DiskBuffered ? 10007u + i % 7u * 1013u : (i % 3u + 1u) * 65536u + (i % 2u ? 0u - sector : sector);
        if (n > at) n = at;
        at -= n;
        disk_put(file, from + at, start + at, n);
    }
}

/** OK: the file could be written in each way, and read back unbuffered it has every byte. It stays there for disk-read. */
static int case_disk_write(Text *t, unsigned unused)
{
    UINT64_ free_mib, start = 0;
    unsigned largest = 0;
    int guard;
    (void)unused;
    const DWORD sector = disk_describe(t, &free_mib);
    HANDLE file = disk_open(CREATE_ALWAYS, FILE_FLAG_NO_BUFFERING);
    if (file == INVALID_HANDLE_VALUE) give_up("CREATE=%llX:ERROR=%llX", 0, GetLastError());
    if (free_mib < DISK_FILE_MIB + DISK_SPARE_MIB) {
        CloseHandle(file);
        DeleteFileA(disk_path);
        give_up("FREE_MIB=%llX:NEEDED=%llX", free_mib, DISK_FILE_MIB + DISK_SPARE_MIB);
    }
    for (unsigned way = 0; way < ARRAYSIZE(disk_ways); ++way) largest = max(largest, disk_ways[way].mib);
    unsigned char *const part = disk_memory((SIZE_T)largest * DISK_MIB);
    for (UINT64_ at = 0; at < (UINT64_)DISK_FILE_MIB * DISK_MIB; at += DISK_MIB) {
        (void)disk_area(at, &guard);
        disk_pattern(part, at, DISK_MIB, guard ? disk_guard_run() : ~disk_run);
        disk_put(file, part, at, DISK_MIB);
    }
    if (!FlushFileBuffers(file)) give_up("FLUSH=%llX:ERROR=%llX", 0, GetLastError());
    CloseHandle(file);
    for (unsigned way = 0; way < ARRAYSIZE(disk_ways); ++way) {
        const UINT64_ bytes = (UINT64_)disk_ways[way].mib * DISK_MIB;
        disk_pattern(part, start, bytes, disk_run);
        file = disk_open(OPEN_EXISTING, disk_ways[way].flags);
        if (file == INVALID_HANDLE_VALUE) give_up("OPEN=%llX:ERROR=%llX", way, GetLastError());
        disk_write_part(file, way, part, start, sector);
        /* The last flush is for the file as a whole: the machine is switched off without a shutdown soon after. */
        if ((way == DiskBuffered || way + 1 == ARRAYSIZE(disk_ways)) && !FlushFileBuffers(file)) give_up("FLUSH=%llX:ERROR=%llX", way + 1ull, GetLastError());
        CloseHandle(file);
        start += bytes + DISK_GUARD_MIB * DISK_MIB;
    }
    VirtualFree(part, 0, MEM_RELEASE);
    file = disk_open(OPEN_EXISTING, FILE_FLAG_NO_BUFFERING);
    if (file == INVALID_HANDLE_VALUE) give_up("OPEN=%llX:ERROR=%llX", ARRAYSIZE(disk_ways), GetLastError());
    const int good = disk_compare(t, file);
    CloseHandle(file);
    return good;
}

/** OK: the file that disk-write left in this run is there and has every byte. It is removed, right or wrong. */
static int case_disk_read(Text *t, unsigned unused)
{
    UINT64_ free_mib;
    (void)unused;
    (void)disk_describe(t, &free_mib);
    const HANDLE file = disk_open(OPEN_EXISTING, FILE_FLAG_NO_BUFFERING);
    if (file == INVALID_HANDLE_VALUE) {
        put(t, "NOFILE=%lu", GetLastError());
        return 0;
    }
    const int good = disk_compare(t, file);
    CloseHandle(file);
    const int removed = DeleteFileA(disk_path) != 0;
    put(t, ":REMOVED=%d", removed);
    return good && removed;
}

/* The order of `all`: the bp- cases last, because a board without hardware breakpoints ends at the first of them. */
static const struct { const char *name; int (*run)(Text *, unsigned); unsigned argument; } cases[] = {
    { "step-new-page", case_step_new_page, 0 },
    { "ticks", case_ticks, 0 },
    { "spin-sleep", case_spin_sleep, 0 },
    { "step-write-code", case_step_write_code, 0 },
    { "dr7-100", case_dr7, 0x100 },
    { "dr7-200", case_dr7, 0x200 },
    { "dr7-300", case_dr7, 0x300 },
    { "dr7-300-step", case_dr7_300_step, 0 },
    { "cpuid-4g", case_edge, 0xa2 },
    { "rdtsc-4g", case_edge, 0x31 },
    { "ss-ud2", case_ss_ud2, 256 },
    { "privileged", case_privileged, 0 },
    { "vmmcall", case_vmmcall, 0 },
    { "svm-cpl3", case_svm_cpl3, 0 },
    { "cpuid-hv", case_cpuid_hv, 0 },
    { "disk-write", case_disk_write, 0 },
    { "disk-read", case_disk_read, 0 },
    { "bp-exec", case_bp_exec, 0 },
    { "bp-write", case_bp_data, 1 },
    { "bp-rw", case_bp_data, 3 },
    { "bp-syscall", case_bp_syscall, 0 },
};

/* ---- the run ---- */
/** 1 if the Administrators group is enabled in this program's token, 0 if not, -1 if Windows does not say. */
static int administrator(void)
{
    unsigned char sid[SECURITY_MAX_SID_SIZE];
    DWORD n = sizeof sid;
    BOOL member;
    return CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, sid, &n) && CheckTokenMembership(NULL, sid, &member) ? member != 0 : -1;
}

static int usage(const char *why, const char *what)
{
    fprintf(stderr, "userprobe: %s %s\nusage: userprobe.exe [--log PATH] [--tag NAME] [--seconds N] [--run N] all | <case>...\ncases:", why, what);
    for (unsigned i = 0; i < ARRAYSIZE(cases); ++i) fprintf(stderr, " %s", cases[i].name);
    fprintf(stderr, "\n");
    return 2;
}

int main(int argc, char **argv)
{
    unsigned chosen[ARRAYSIZE(cases)], n = 0, ok = 0, wrong = 0;
    const char *tag = "none", *path = NULL;
    Text words = { { 0 }, 0 };
    OSVERSIONINFOW version = { sizeof version };

    for (int a = 1; a < argc; ++a) {
        if (!strcmp(argv[a], "--log") && a + 1 < argc) { path = argv[++a]; continue; }
        if (!strcmp(argv[a], "--tag") && a + 1 < argc) {
            tag = argv[++a];
            if (!*tag || strlen(tag) > 40 || strspn(tag, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != strlen(tag))
                return usage("bad tag", tag);
            continue;
        }
        if (!strcmp(argv[a], "--seconds") && a + 1 < argc) {
            const int seconds = atoi(argv[++a]);
            if (seconds < 1 || seconds > 600) return usage("bad seconds", argv[a]);
            ticks_seconds = (unsigned)seconds;
            continue;
        }
        if (!strcmp(argv[a], "--run") && a + 1 < argc) {
            const char *number = argv[++a];
            disk_run = strtoull(number, NULL, 10);
            if (!disk_run || strlen(number) > 18 || strspn(number, "0123456789") != strlen(number)) return usage("bad run", number);
            continue;
        }
        const int all = !strcmp(argv[a], "all");
        unsigned found = 0;
        for (unsigned i = 0; i < ARRAYSIZE(cases); ++i) {
            if (!all && strcmp(argv[a], cases[i].name)) continue;
            for (unsigned k = 0; k < n; ++k)
                if (chosen[k] == i) return usage("named twice:", cases[i].name);
            chosen[n++] = i;
            ++found;
        }
        if (!found) return usage("unknown word", argv[a]);
    }
    if (!n) return usage("no case", "named");
    if (path) {
        char last = '\n';
        DWORD got;
        log_file = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_FLAG_WRITE_THROUGH, NULL);
        if (log_file == INVALID_HANDLE_VALUE) return usage("cannot open", path);
        /* An earlier run may have ended with the machine in the middle of a line: begin a new one. */
        if (SetFilePointer(log_file, -1, NULL, FILE_END) != INVALID_SET_FILE_POINTER) (void)ReadFile(log_file, &last, 1, &got, NULL);
        SetFilePointer(log_file, 0, NULL, FILE_END);
        if (last != '\n') emit("");
    }
    LONG (WINAPI *get_version)(OSVERSIONINFOW *) =
        (LONG (WINAPI *)(OSVERSIONINFOW *))(ULONG_PTR)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    if (get_version) (void)get_version(&version);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (!AddVectoredExceptionHandler(1, on_exception)) return 2;

    for (unsigned i = 0; i < n; ++i) put(&words, "%s%s", i ? "," : "", cases[chosen[i]].name);
    emit("USERPROBE:RUN:V=1:TAG=%s:REV=%s:WINDOWS=%lu.%lu.%lu:ADMIN=%d:WORDS=%s", tag, USERPROBE_REV, version.dwMajorVersion,
         version.dwMinorVersion, version.dwBuildNumber, administrator(), words.at);
    for (unsigned i = 0; i < n; ++i) {
        Text values = { { 0 }, 0 };
        current_case = cases[chosen[i]].name;
        emit("USERPROBE:%s:BEGIN", current_case);
        const int good = cases[chosen[i]].run(&values, cases[chosen[i]].argument);
        expect(0, CatchNone, 0);
        emit("USERPROBE:%s:%s:%s", current_case, good ? "OK" : "WRONG", values.at);
        if (good) ++ok; else ++wrong;
    }
    emit("USERPROBE:END:ok=%u:wrong=%u", ok, wrong);
    return wrong != 0;
}
