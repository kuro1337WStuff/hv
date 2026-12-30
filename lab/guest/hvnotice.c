/* hvnotice.c - what a program can notice when an analysis has traps on one of its code pages. It asks no hypervisor and knows of none: it
 * looks at its own bytes, its own breakpoints and its own times, and says what it saw. lab/hvnotice_rows.py compares the lines of several boots.
 *
 * Usage: hvnotice.exe         orders come on the standard input, one in a line; its end ends the program
 *   spin 1|0         a thread that computes in this program's own code, where `find` of hvorder.py meets it at CPL 3; and its end
 *   bytes N          N times: reads its page .site in three ways and compares it with the file of this program; then changes code there
 *   breaks PHASE N   N times: runs into its own hardware breakpoints. PHASE: none, beside, same, four
 *   times ROUNDS     single executes, reads and writes, ROUNDS (1 to ROUNDS_MOST) of each kind in each of two groups
 *   frames N         N times: stops a thread that runs `site` in a loop, and N times one in a string instruction; looks at its flags
 *   end
 *
 * Pages. hvnotice.asm makes the same code page twice, each alone in its section. In .site are the two places that an analysis traps, `site`
 * and `fault`; .ran only runs. A third page, `data`, has the same bytes and never runs. Both code pages are made private to this process
 * before the first order, so that no later write gives them another frame.
 *
 * bytes. Three readers: `inside`, an instruction in the page itself; `outside`, the same thread from another page; `other`, a thread on another
 * processor while the first one is held in the page. Behind that `changed`: the constant of an instruction in the page is written, read back and
 * run, all on one processor: "No special action is needed by software for such updates to be immediately recognized" (24593 Rev. 3.46, physical
 * p. 670).
 *
 * breaks. The breakpoints are set from outside of the thread that runs into them. Each is reached once in a pass:
 *   DR0  the instruction at `ran`      DR1  the instruction at `site`, where the analysis has its trap
 *   DR2  a write of four bytes         DR3  a read of four bytes, set for reads and writes
 * `none` has none of them; `beside` all but DR1, so a register is free and the trap is not at one of them; `same` all but DR3; `four` all. In
 * each phase also: the flags that PUSHFQ pushes as the first instruction of `site` and of `ran`, and those in the frame of a page fault at
 * `fault`. By 24593 Rev. 3.46, physical pages: DR6 has the bit of the breakpoint (857); one on an instruction comes before it, with RF = 0 in the
 * frame, and the handler has to set RF to go on (517, 869); one on data comes behind the access (870); the frame of another exception normally
 * has RF = 1 (517, 713). PUSHF never shows RF (24594 Rev. 3.39, physical p. 1627).
 * DR0 to DR3 are kept at each report and at each page fault, as words, so that an address of the analysis in one of them is seen if Windows hands it
 * on. Whether Windows takes them from the processor each time or from what it has kept of the thread is not known here. In `none`, where the thread
 * has no breakpoint, nothing shows that this look can see an address at all: where it was tried, Windows gave DR1 back as 0 when it had been told an
 * address with DR7 = 0. So 0 there says nothing about the processor.
 * A #DB that no breakpoint of the program can have caused is reported at `elsewhere`, or at `fault` for the trap there. One in another thread or in
 * another order is a stray, and one between two orders counts for the later one. Each goes on with RF = 1, so none comes twice for one instruction.
 * The trap at `fault` has a register in `none` only, for `site` gets the free one of `beside` and `same`. The frame there has RF = 1 without an
 * analysis too, so it can show an RF that is lost and not one that is too much.
 *
 * times. One thread on one processor, and a counting thread on another one. In front of each sample the page has run and was read once, not timed
 * (for `data` it was .ran that ran), so no sample is the first run behind a write, and none is the first read behind a visit to a trapped page: what
 * those two cost is not measured. The order within a round is drawn anew each time, from the same numbers in every boot. A time this short "is not
 * guaranteed to be identical each time it is made" (24593 Rev. 3.46, physical p. 887), so there are many samples, in two groups that differ in
 * nothing: what they differ by is the noise.
 * RDTSCP waits until "all older instructions" have retired (24594 Rev. 3.39, physical p. 1771), RDTSC does not (p. 1769); LFENCE keeps the
 * access behind the first of them where it serializes dispatch, which `lfence=1` says (p. 1548). There is a rest behind every BURST rounds. It is
 * for the hypervisor of this repository: more than IpTrackCycles writes without a quiet second open a page (ip_track.h), and traps
 * that take most of the time are paused (ip_trap.h). So this measures single accesses, and not a loop.
 * The count can stand still while its processor does not run, behind a rest above all. So each burst begins when the count has moved, or after
 * COUNT_MS without that, and the line `bursts` says how long it took and how far the count came in the burst: the reader leaves out the count
 * where it stood.
 * It can also stand still in the burst, or come in jumps. Then a quarter of the samples or more have a count of 0, the limit of the reader too, and
 * the burst is taken again, behind another rest, AGAIN_MOST times in one order at most: each costs REST_MS, up to COUNT_MS, and its samples, so all
 * of them take some 72 to 102 s. In the last three boots of trial 656 5 or 6 of 20 bursts were good. If each is so by itself, 60 more give the 13
 * good ones that the reader needs of 20 in 97 of 100 orders at 5 of 20, and 40 more only in 77. The count is then that of the last time. The TSC
 * times stay those of the first time, so no count ever chooses them, and the two clocks have other samples in such a burst.
 *
 * frames. Which flags does an interrupt push that comes at the instruction which the analysis resumes? The frame is on the stack of the kernel.
 * SuspendThread() has a thread interrupted where it runs, and GetThreadContext() gives the flags of that frame. Without an analysis RF is 0 at
 * `site`. A stop falls where it falls: `there` is how many were at the place.
 * Does this way of looking show RF at all? A thread that is stopped within a long string instruction gets RF = 1, which stays until the
 * instruction is done (24593 Rev. 3.46, physical p. 517), goes on, and is stopped again within the same one: this second stop has to show it.
 * The manual also says there that an interrupted string instruction normally gets RF = 1 in the frame by itself. That is no use as the check:
 * where this was tried without a hypervisor, Windows showed RF = 0 there.
 *
 * Lines: `hvnotice begin pid= base= bytes= negative= form=`, `place= address=`, `processors measured= other= lfence=`, `hvnotice ready`. `form` is 3;
 * that of trial 656 is 2 and had no `again`; the program of trials 652 and 653 did not print it, and had no `regs` and no `strays`. Then for the orders
 *   bytes who= passes= differ= first= read= file=             `read` and `file`: a sum over the page, the last one that was read
 *   changed rounds= read_wrong= ran_wrong=
 *   set phase= wanted= dr7= regs=                             `dr7` and `regs`: as Windows gives them back
 *   seen phase= at= n= dr6= dr7= flags= regs=                 one line for each different set of values, hexadecimal but for `n`. `at` is where
 *                                                             it was: ran, site, store, load, fault, elsewhere; pushf-ran, pushf-site;
 *                                                             fault-ran, fault-site; or `lost`, for which there was no room. `flags` without
 *                                                             the arithmetic ones. DR6 and DR7 are 0 where no breakpoint was reported.
 *                                                             `regs`: DR0 to DR3, each as 0, the name of a place, or an address that is none;
 *                                                             `-` where they were not read
 *   bursts n= rounds= waited= ticks= moved= again=            `rounds` in a burst; then one number for each burst: TSC ticks from the end of the
 *                                                             rest until the count moved, and of the burst; how far the count came in it, all
 *                                                             three of the last time; how often it was taken again
 *   time op= page= group= clock= n= values=                   the samples in the order of the rounds; `clock` is tsc or count
 *   stopped at= stops= there= rf=                             `at`: site or string; `there`: at the place, and for `string` twice in the same
 *                                                             instruction, which had gone on; `rf`: how many of those showed RF = 1
 *   spin=
 * and at the end of each order but `spin` `done=<order> calls= faults= results_wrong= strays= ms=`: how often the two trapped instructions ran, how
 * many calls returned something wrong, and how many strays came. At the end `hvnotice-v1 result=DONE`.
 * Exit code: 0; 1 for a bad order, or if something that this program needs is missing.
 *
 * Negatives, for the reader; the line `begin` names them:
 *   HVNOTICE_ONE_BYTE  one byte of .site is another one than in the file
 *   HVNOTICE_OLD_CODE  `changed` reads and runs a page that did not get the change
 *   HVNOTICE_THREE     the phase `four` sets three breakpoints
 *   HVNOTICE_ADDRESS   in `beside` DR1 has the address of `site`, though DR7 does not turn it on: what a trap that leaks its address would show
 *   HVNOTICE_SLOW      each timed read of `site` takes SLOW_TICKS or more */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PAGE = 0x1000, FAULT_BYTES = 2, WRITTEN = 0x800, CHANGED = 0x7f0, CHANGES = 6, BURST = 3, REST_MS = 1200, COUNT_MS = 500, AGAIN_MOST = 60, PASS_MS = 15,
       ROUNDS_MOST = 500, KINDS = 64, STOP_MS = 100, STOP_US = 1500, AGAIN_US = 300, STRING = 16 << 20, SLOW_TICKS = 1000 };
enum { FLAG_RF = 0x10000 };

/* hvnotice.asm */
extern unsigned char site_begin[PAGE], ran_begin[PAGE];
extern const unsigned char at_stored[], at_loaded[], at_string[];
ULONG64 site_site(ULONG64 x, ULONG64 *flags);
ULONG64 ran_site(ULONG64 x, ULONG64 *flags);
ULONG site_fault(const ULONG *at);
ULONG ran_fault(const ULONG *at);
ULONG site_value(void);
ULONG ran_value(void);
void site_stay(ULONG64 x, ULONG64 *flags, volatile LONG *inside);
void site_copy(void *to, ULONG64 x, ULONG64 *flags);
void at_store(ULONG *to, ULONG value);
ULONG at_load(const ULONG *from);
void string_read(const void *from, SIZE_T bytes);

static unsigned char filed[PAGE];         /* .site as the file has it */
static unsigned char *data;               /* the page that never runs */
static const ULONG *nobody;               /* a page that nobody may read */
static DWORD_PTR measured, other;         /* one processor each */
static ULONG64 calls, faults, wrong;      /* of this order */
static volatile LONG spinning, counting, inside;
static volatile LONG strays;              /* the #DBs outside of run_into() since the last line `done` */
static __declspec(align(64)) volatile LONG64 counter;

/** End the program: something that it needs is not there. */
static void missing(const char *what)
{
    printf("hvnotice-v1 result=MISSING what=%s error=%lu\n", what, GetLastError());
    exit(1);
}
static ULONG64 sum_of(const unsigned char *page)
{
    ULONG64 sum = 0xcbf29ce484222325; /* FNV-1a */
    for (unsigned i = 0; i < PAGE; ++i) sum = (sum ^ page[i]) * 0x100000001b3;
    return sum;
}
static double ms_since(LARGE_INTEGER begun)
{
    LARGE_INTEGER now, hz;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&hz);
    return (double)(now.QuadPart - begun.QuadPart) * 1000.0 / (double)hz.QuadPart;
}
/** One call of the trapped place, whose result is checked. @return the flags that it pushed */
static ULONG64 call_site(ULONG64 x)
{
    ULONG64 flags = 0;
    wrong += site_site(x, &flags) != 3 * x + 1;
    ++calls;
    return flags;
}
static ULONG64 call_ran(ULONG64 x)
{
    ULONG64 flags = 0;
    wrong += ran_site(x, &flags) != 3 * x + 1;
    return flags;
}
static void protect(void *page, DWORD how)
{
    DWORD before;
    if (!VirtualProtect(page, PAGE, how, &before)) missing("protection");
}

/* ---- the program and its file ---- */
/** The bytes of the section .site in the file that this process was started from. Behind its end a page has zeros. */
static void read_file(void)
{
    wchar_t path[MAX_PATH];
    LARGE_INTEGER size;
    DWORD got = 0;
    const DWORD length = GetModuleFileNameW(0, path, MAX_PATH);
    const HANDLE file = length && length < MAX_PATH ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0) : INVALID_HANDLE_VALUE;
    if (file == INVALID_HANDLE_VALUE || !GetFileSizeEx(file, &size) || size.QuadPart > 1 << 24) missing("file");
    unsigned char *const bytes = malloc((size_t)size.QuadPart);
    if (!bytes || !ReadFile(file, bytes, (DWORD)size.QuadPart, &got, 0) || got != size.QuadPart) missing("file");
    CloseHandle(file);
    const IMAGE_NT_HEADERS *const head = (const IMAGE_NT_HEADERS *)(bytes + ((const IMAGE_DOS_HEADER *)bytes)->e_lfanew);
    const IMAGE_SECTION_HEADER *const section = IMAGE_FIRST_SECTION(head);
    int found = 0;
    for (unsigned i = 0; i < head->FileHeader.NumberOfSections; ++i) {
        if (memcmp(section[i].Name, ".site\0\0", 8)) continue;
        memcpy(filed, bytes + section[i].PointerToRawData, min(section[i].SizeOfRawData, PAGE));
        ++found;
    }
    free(bytes);
    if (found != 1) missing("section");
}
/** Give both code pages frames of their own: the first write to a page of a file does that, and leaves the bytes as they are. */
static void own_pages(void)
{
    unsigned char *const page[] = {site_begin, ran_begin};
    for (int i = 0; i < 2; ++i) {
        protect(page[i], PAGE_EXECUTE_READWRITE);
        *(volatile unsigned char *)(page[i] + WRITTEN) = page[i][WRITTEN];
#ifdef HVNOTICE_ONE_BYTE
        if (!i) page[i][CHANGED] ^= 1;
#endif
        protect(page[i], PAGE_EXECUTE_READ);
    }
}

/* ---- bytes ---- */
typedef struct { const char *who; unsigned rounds, passes, first; ULONG64 differ, sum; } Reader;

static void compare(Reader *r, const unsigned char *got)
{
    for (unsigned i = 0; i < PAGE; ++i) {
        if (got[i] == filed[i]) continue;
        if (!r->differ++) r->first = i;
    }
    ++r->passes;
    r->sum = sum_of(got);
}
/** On the other processor: whenever the first thread is in the page, read it, and let that thread go. */
static DWORD WINAPI read_beside(void *reader)
{
    Reader *const r = reader;
    static unsigned char got[PAGE];
    while (r->passes < r->rounds) {
        while (inside != 1) _mm_pause();
        memcpy(got, site_begin, PAGE);
        InterlockedExchange(&inside, 0);
        compare(r, got);
    }
    return 0;
}
/** Read the page `rounds` times in each of the three ways. For the last one this thread is held in the page meanwhile. */
static void bytes(unsigned rounds)
{
    static unsigned char got[PAGE];
    Reader in = {"inside", rounds, 0, 0, 0, 0}, out = {"outside", rounds, 0, 0, 0, 0}, far_one = {"other", rounds, 0, 0, 0, 0};
    const Reader *const all[] = {&in, &out, &far_one};
    ULONG64 flags;
    InterlockedExchange(&inside, 0);
    const HANDLE thread = CreateThread(0, 0, read_beside, &far_one, CREATE_SUSPENDED, 0);
    if (!thread || !SetThreadAffinityMask(thread, other) || ResumeThread(thread) == (DWORD)-1) missing("thread");
    for (unsigned i = 0; i < rounds; ++i) {
        site_copy(got, i, &flags);
        ++calls;
        compare(&in, got);
        call_site(i);
        memcpy(got, site_begin, PAGE);
        compare(&out, got);
        site_stay(i, &flags, &inside);
        ++calls;
        Sleep(PASS_MS);
    }
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    for (int i = 0; i < 3; ++i)
        printf("bytes who=%s passes=%u differ=%llu first=%x read=%016llx file=%016llx\n", all[i]->who, all[i]->passes, all[i]->differ, all[i]->first,
               all[i]->sum, sum_of(filed));
}
/** Write the constant of site_value(), read it back and run it. The last round brings the old one back. */
static void change(void)
{
    volatile ULONG *const at = (volatile ULONG *)((ULONG_PTR)site_value + 1);
#ifdef HVNOTICE_OLD_CODE
    ULONG (*const run)(void) = ran_value;
#else
    ULONG (*const run)(void) = site_value;
#endif
    const volatile ULONG *const read = (const volatile ULONG *)((ULONG_PTR)run + 1);
    const ULONG old = *at;
    unsigned read_wrong = 0, ran_wrong = 0;
    protect(site_begin, PAGE_EXECUTE_READWRITE);
    for (unsigned i = 1; i <= CHANGES; ++i) {
        const ULONG value = i == CHANGES ? old : old + i;
        *at = value;
        read_wrong += *read != value;
        ran_wrong += run() != value;
    }
    protect(site_begin, PAGE_EXECUTE_READ);
    printf("changed rounds=%d read_wrong=%u ran_wrong=%u\n", CHANGES, read_wrong, ran_wrong);
}

/* ---- breaks ---- */
typedef struct { const char *at; ULONG64 dr6, dr7, flags, n, dr[4]; int has; } Seen; /* `has`: DR0 to DR3 were read */
static struct { Seen seen[KINDS]; unsigned used, passes; ULONG64 lost; DWORD thread; HANDLE ready, go, done, leave; } b;
static volatile ULONG stored, loaded;

/** The arithmetic flags are left out: they are those of the compiler's code in front. @param dr DR0 to DR3, or 0 */
static void saw(const char *at, ULONG64 dr6, ULONG64 dr7, ULONG64 flags, const ULONG64 *dr)
{
    static const ULONG64 none[4] = {0};
    const int has = dr != 0;
    unsigned i = 0;
    if (!has) dr = none;
    flags &= ~0x8d5ull;
    while (i < b.used && (strcmp(b.seen[i].at, at) || b.seen[i].dr6 != dr6 || b.seen[i].dr7 != dr7 || b.seen[i].flags != flags || b.seen[i].has != has
                          || memcmp(b.seen[i].dr, dr, sizeof none))) ++i;
    if (i == KINDS) { ++b.lost; return; }
    if (i == b.used) b.seen[b.used++] = (Seen){at, dr6, dr7, flags, 0, {dr[0], dr[1], dr[2], dr[3]}, has};
    ++b.seen[i].n;
}
/** DR0 to DR3 as words, for an address is another one in each boot, and the end of the line. */
static void print_registers(const ULONG64 *dr)
{
    const struct { const char *name; ULONG64 at; } places[] = {{"0", 0}, {"ran", (ULONG_PTR)ran_site}, {"site", (ULONG_PTR)site_site},
        {"fault", (ULONG_PTR)site_fault}, {"store", (ULONG_PTR)&stored}, {"load", (ULONG_PTR)&loaded}};
    printf(" regs=");
    for (unsigned i = 0; i < 4; ++i) {
        unsigned p = 0;
        while (p < sizeof places / sizeof *places && places[p].at != dr[i]) ++p;
        if (i) printf(",");
        if (p < sizeof places / sizeof *places) printf("%s", places[p].name);
        else printf("%llx", dr[i]);
    }
    printf("\n");
}
static LONG CALLBACK on_exception(EXCEPTION_POINTERS *info)
{
    CONTEXT *const c = info->ContextRecord;
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    const int mine = GetCurrentThreadId() == b.thread;
    if (mine && code == (DWORD)EXCEPTION_ACCESS_VIOLATION && (c->Rip == (ULONG_PTR)site_fault || c->Rip == (ULONG_PTR)ran_fault)) {
        saw(c->Rip == (ULONG_PTR)site_fault ? "fault-site" : "fault-ran", 0, 0, c->EFlags, &c->Dr0); /* no #DB: what DR6 has is from before */
        c->Rip += FAULT_BYTES;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code != (DWORD)EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    const char *const at = c->Rip == (ULONG_PTR)ran_site ? "ran" : c->Rip == (ULONG_PTR)site_site ? "site" : c->Rip == (ULONG_PTR)site_fault ? "fault"
                         : c->Rip == (ULONG_PTR)at_stored ? "store" : c->Rip == (ULONG_PTR)at_loaded ? "load" : "elsewhere";
    if (mine) saw(at, c->Dr6, c->Dr7, c->EFlags, &c->Dr0);
    else InterlockedIncrement(&strays);
    /* An instruction with a breakpoint in front has to run now. Behind an access the next instruction is a NOP without one, and takes RF away. */
    c->EFlags |= FLAG_RF;
    return EXCEPTION_CONTINUE_EXECUTION;
}
static DWORD WINAPI run_into(void *unused)
{
    (void)unused;
    SetEvent(b.ready);
    WaitForSingleObject(b.go, INFINITE);
    for (unsigned i = 0; i < b.passes; ++i) {
        saw("pushf-ran", 0, 0, call_ran(i), 0);
        saw("pushf-site", 0, 0, call_site(i), 0);
        at_store((ULONG *)&stored, i);
        at_load((const ULONG *)&loaded);
        ran_fault(nobody);
        site_fault(nobody);
        ++faults;
        Sleep(PASS_MS);
    }
    SetEvent(b.done);
    WaitForSingleObject(b.leave, INFINITE);
    return 0;
}
/** The debug registers of a thread that waits. SuspendThread() only asks; GetThreadContext() returns when it has happened. */
static void debug_registers(HANDLE thread, CONTEXT *c, int set)
{
    CONTEXT now = {0};
    now.ContextFlags = c->ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (SuspendThread(thread) == (DWORD)-1 || !GetThreadContext(thread, &now) || set && !SetThreadContext(thread, c) || ResumeThread(thread) == (DWORD)-1)
        missing("context");
    if (!set) *c = now;
}
/** @return 0: there is no such phase */
static int breaks(const char *phase, unsigned passes)
{
    static const struct { const char *name; unsigned registers; } phases[] = {{"none", 0}, {"beside", 13}, {"same", 7}, {"four", 15}};
    const ULONG64 at[4] = {(ULONG_PTR)ran_site, (ULONG_PTR)site_site, (ULONG_PTR)&stored, (ULONG_PTR)&loaded};
    static const ULONG64 kind[4] = {0, 0, 13, 15}; /* LEN and R/W: an instruction; a write, and a read or write, of four bytes (859 to 861) */
    CONTEXT c = {0}, end = {0};
    unsigned p = 0, set;
    ULONG64 wanted = 0;
    while (p < 4 && strcmp(phases[p].name, phase)) ++p;
    if (p == 4) return 0;
    for (unsigned i = 0; i < 4; ++i) if (phases[p].registers >> i & 1) wanted |= 1ull << 2 * i | kind[i] << (16 + 4 * i);
    set = phases[p].registers;
#ifdef HVNOTICE_THREE
    if (set == 15) set = 7;
#endif
    for (unsigned i = 0; i < 4; ++i) {
        if (!(set >> i & 1)) continue;
        (&c.Dr0)[i] = at[i];
        c.Dr7 |= 1ull << 2 * i | kind[i] << (16 + 4 * i);
    }
#ifdef HVNOTICE_ADDRESS
    if (set == 13) c.Dr1 = at[1];
#endif
    b.used = 0;
    b.lost = 0;
    b.passes = passes;
    const HANDLE thread = CreateThread(0, 0, run_into, 0, CREATE_SUSPENDED, &b.thread);
    if (!thread || !SetThreadAffinityMask(thread, measured) || ResumeThread(thread) == (DWORD)-1) missing("thread");
    WaitForSingleObject(b.ready, INFINITE);
    debug_registers(thread, &c, 1);
    debug_registers(thread, &end, 0);
    printf("set phase=%s wanted=%llx dr7=%llx", phase, wanted, end.Dr7);
    print_registers(&end.Dr0);
    SetEvent(b.go);
    WaitForSingleObject(b.done, INFINITE);
    memset(&c, 0, sizeof c);
    debug_registers(thread, &c, 1);
    SetEvent(b.leave);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    b.thread = 0;
    for (unsigned i = 0; i < b.used; ++i) {
        printf("seen phase=%s at=%s n=%llu dr6=%llx dr7=%llx flags=%llx", phase, b.seen[i].at, b.seen[i].n, b.seen[i].dr6, b.seen[i].dr7, b.seen[i].flags);
        if (b.seen[i].has) print_registers(b.seen[i].dr);
        else printf(" regs=-\n");
    }
    if (b.lost) printf("seen phase=%s at=lost n=%llu dr6=0 dr7=0 flags=0 regs=-\n", phase, b.lost);
    return 1;
}

/* ---- times ---- */
enum { Execute, Read, Write, Ops };
enum { Site, Ran, Data, Pages };
enum { Groups = 2, Each = 8 }; /* of the nine pairs of an access and a page one does not exist: `data` never runs */
static const char *const op_name[] = {"execute", "read", "write"}, *const page_name[] = {"site", "ran", "data"};
static ULONG64 took[Each][Groups][2][ROUNDS_MOST];
static ULONG64 waited[ROUNDS_MOST], ticks_of[ROUNDS_MOST], moved[ROUNDS_MOST], again[ROUNDS_MOST]; /* of each burst */

static DWORD WINAPI count(void *unused)
{
    (void)unused;
    while (counting) ++counter;
    return 0;
}
/** Wait until the count moves, for COUNT_MS at most. @return TSC ticks */
static ULONG64 until_it_counts(void)
{
    const LONG64 before = counter;
    const ULONG64 from = __rdtsc();
    LARGE_INTEGER begun;
    QueryPerformanceCounter(&begun);
    while (counter == before && ms_since(begun) < COUNT_MS) _mm_pause();
    return __rdtsc() - from;
}
static void print_list(const char *name, const ULONG64 *values, unsigned n)
{
    printf(" %s=", name);
    for (unsigned i = 0; i < n; ++i) printf(i ? ",%llu" : "%llu", values[i]);
}
/** One access between two readings of both clocks. What runs or is touched here did so once just before, untimed. */
static void sample(unsigned op, unsigned page, ULONG64 *ticks, ULONG64 *counted)
{
    unsigned char *const at[] = {site_begin, ran_begin, data};
    volatile unsigned char *const byte = at[page] + WRITTEN;
    ULONG64 (*const run)(ULONG64, ULONG64 *) = page == Site ? site_site : ran_site;
    ULONG64 flags, result = 1, from, to;
    LONG64 first, last;
    unsigned cpu;
    if (page == Site) call_site(0); else call_ran(0);
    (void)*byte;
    first = counter;
    _mm_lfence();
    from = __rdtscp(&cpu);
    _mm_lfence();
    if (op == Execute) result = run(0, &flags);
    else if (op == Read) (void)*byte;
    else *byte = 0xcc; /* what it has already */
#ifdef HVNOTICE_SLOW
    if (op == Read && page == Site) while (__rdtsc() - from < SLOW_TICKS) _mm_pause();
#endif
    to = __rdtscp(&cpu);
    _mm_lfence();
    last = counter;
    wrong += result != 1;
    calls += op == Execute && page == Site;
    *ticks = to - from;
    *counted = (ULONG64)(last - first);
}

/** One burst: a rest, and `rounds` rounds of every access from round `begin` on. A burst that is taken again (again[burst]) leaves the TSC times alone.
 * @return whether the count was a clock in it: fewer than a quarter of its samples are 0 */
static int burst_of(unsigned burst, unsigned begin, unsigned rounds, unsigned *order, ULONG64 *random)
{
    unsigned zeros = 0;
    Sleep(REST_MS);
    waited[burst] = until_it_counts();
    const LONG64 first = counter;
    const ULONG64 from = __rdtsc();
    for (unsigned round = begin; round < begin + rounds; ++round) {
        for (unsigned i = Each * Groups - 1; i; --i) {
            *random ^= *random << 13; *random ^= *random >> 7; *random ^= *random << 17;
            const unsigned j = (unsigned)(*random % (i + 1)), kept = order[i];
            order[i] = order[j];
            order[j] = kept;
        }
        for (unsigned i = 0; i < Each * Groups; ++i) {
            const unsigned which = order[i] / Groups, group = order[i] % Groups;
            const unsigned op = which < 2 ? Execute : which < 5 ? Read : Write;
            ULONG64 ticks, counted;
            sample(op, op == Execute ? which : (which - 2) % Pages, &ticks, &counted);
            if (!again[burst]) took[which][group][0][round] = ticks;
            took[which][group][1][round] = counted;
            zeros += !counted;
        }
    }
    ticks_of[burst] = __rdtsc() - from;
    moved[burst] = (ULONG64)(counter - first);
    return 4 * zeros < rounds * Each * Groups;
}

static void times(unsigned rounds)
{
    unsigned order[Each * Groups], more = AGAIN_MOST;
    ULONG64 random = 0x9e3779b97f4a7c15;
    const unsigned bursts = (rounds + BURST - 1) / BURST;
    const HANDLE me = GetCurrentThread();
    const int before = GetThreadPriority(me);
    counting = 1;
    const HANDLE thread = CreateThread(0, 0, count, 0, CREATE_SUSPENDED, 0);
    if (!thread || !SetThreadAffinityMask(thread, other) || !SetThreadPriority(thread, THREAD_PRIORITY_HIGHEST) || ResumeThread(thread) == (DWORD)-1)
        missing("thread");
    SetThreadPriority(me, THREAD_PRIORITY_HIGHEST);
    protect(site_begin, PAGE_EXECUTE_READWRITE);
    protect(ran_begin, PAGE_EXECUTE_READWRITE);
    site_begin[WRITTEN] = ran_begin[WRITTEN] = data[WRITTEN] = 0xcc; /* the first write behind protect() is a page fault of Windows */
    for (unsigned i = 0; i < Each * Groups; ++i) order[i] = i;
    for (unsigned burst = 0; burst < bursts; ++burst) {
        const unsigned begin = burst * BURST;
        again[burst] = 0;
        while (!burst_of(burst, begin, min(BURST, rounds - begin), order, &random) && more) {
            --more;
            ++again[burst];
        }
    }
    protect(site_begin, PAGE_EXECUTE_READ);
    protect(ran_begin, PAGE_EXECUTE_READ);
    SetThreadPriority(me, before);
    InterlockedExchange(&counting, 0);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    printf("bursts n=%u rounds=%d", bursts, BURST);
    print_list("waited", waited, bursts);
    print_list("ticks", ticks_of, bursts);
    print_list("moved", moved, bursts);
    print_list("again", again, bursts);
    printf("\n");
    for (unsigned which = 0; which < Each; ++which)
        for (unsigned group = 0; group < Groups; ++group)
            for (unsigned clock = 0; clock < 2; ++clock) {
                const unsigned op = which < 2 ? Execute : which < 5 ? Read : Write;
                printf("time op=%s page=%s group=%u clock=%s n=%u", op_name[op], page_name[op == Execute ? which : (which - 2) % Pages], group,
                       clock ? "count" : "tsc", rounds);
                print_list("values", took[which][group][clock], rounds);
                printf("\n");
            }
}

/* ---- frames ---- */
enum { Rest, InSite, InString, Leave };
static volatile LONG wanted_there, is_there;
static unsigned char *string;

static DWORD WINAPI be_stopped(void *unused)
{
    LONG what;
    (void)unused;
    while ((what = wanted_there) != Leave) {
        is_there = what;
        if (what == InSite) call_site(0);
        else if (what == InString) string_read(string, STRING);
        else Sleep(1);
    }
    return 0;
}
static void stop_it(HANDLE thread, CONTEXT *c)
{
    c->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (SuspendThread(thread) == (DWORD)-1 || !GetThreadContext(thread, c)) missing("context");
}
static void go_on(HANDLE thread)
{
    if (ResumeThread(thread) == (DWORD)-1) missing("context");
}
static void busy(double ms)
{
    LARGE_INTEGER begun;
    QueryPerformanceCounter(&begun);
    while (ms_since(begun) < ms) _mm_pause();
}
/** Stop the thread of be_stopped() `stops` times at each of the two places, and look at the flags where it was. It rests between two stops, as
 * the bursts of times() do. */
static void frames(unsigned stops)
{
    ULONG64 random = 0x9e3779b97f4a7c15;
    wanted_there = is_there = Rest;
    const HANDLE thread = CreateThread(0, 0, be_stopped, 0, CREATE_SUSPENDED, 0);
    if (!thread || !SetThreadAffinityMask(thread, other) || ResumeThread(thread) == (DWORD)-1) missing("thread");
    for (LONG what = InSite; what <= InString; ++what) {
        const ULONG_PTR at = what == InSite ? (ULONG_PTR)site_site : (ULONG_PTR)at_string;
        unsigned there = 0, rf = 0;
        for (unsigned i = 0; i < stops; ++i) {
            CONTEXT c = {0};
            Sleep(STOP_MS);
            random ^= random << 13; random ^= random >> 7; random ^= random << 17;
            InterlockedExchange(&wanted_there, what);
            while (is_there != what) _mm_pause();
            busy((double)(random % STOP_US) / 1000.0);
            stop_it(thread, &c);
            int in = c.Rip == at;
            if (in && what == InString) {
                const ULONG64 left = c.Rcx;
                c.EFlags |= FLAG_RF;
                if (!SetThreadContext(thread, &c)) missing("context");
                go_on(thread);
                busy(AGAIN_US / 1000.0);
                stop_it(thread, &c);
                in = c.Rip == at && c.Rcx < left;
            }
            InterlockedExchange(&wanted_there, Rest);
            go_on(thread);
            while (is_there != Rest) _mm_pause();
            there += in;
            rf += in && (c.EFlags & FLAG_RF);
        }
        printf("stopped at=%s stops=%u there=%u rf=%u\n", what == InSite ? "site" : "string", stops, there, rf);
    }
    InterlockedExchange(&wanted_there, Leave);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
}

/* ---- the program ---- */
static DWORD WINAPI spin(void *unused)
{
    (void)unused;
    while (spinning) _mm_pause();
    return 0;
}
/** The two highest processors: the image of this repository listens for orders on processor 0. */
static void processors(void)
{
    DWORD_PTR mine, all;
    int info[4];
    if (!GetProcessAffinityMask(GetCurrentProcess(), &mine, &all) || !(mine & (mine - 1))) missing("processors");
    for (measured = (DWORD_PTR)1 << 63; !(measured & mine); measured >>= 1) {}
    for (other = measured >> 1; !(other & mine); other >>= 1) {}
    if (!SetThreadAffinityMask(GetCurrentThread(), measured)) missing("processors");
    __cpuid(info, (int)0x80000001);
    if (!(info[3] >> 27 & 1)) missing("rdtscp"); /* 24593 Rev. 3.46, physical p. 887 */
    __cpuid(info, (int)0x80000000);
    int serializes = 0;
    if ((unsigned)info[0] >= 0x80000021) {
        __cpuid(info, (int)0x80000021);
        serializes = info[0] >> 2 & 1;
    }
    printf("processors measured=%llx other=%llx lfence=%d\n", (ULONG64)measured, (ULONG64)other, serializes);
}

int main(void)
{
    unsigned char *const base = (unsigned char *)GetModuleHandleW(0);
    const IMAGE_NT_HEADERS *const head = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    const char *const negative =
#if defined(HVNOTICE_ONE_BYTE)
        "one-byte";
#elif defined(HVNOTICE_OLD_CODE)
        "old-code";
#elif defined(HVNOTICE_THREE)
        "three";
#elif defined(HVNOTICE_ADDRESS)
        "address";
#elif defined(HVNOTICE_SLOW)
        "slow";
#else
        "none";
#endif
    char line[128], phase[16];
    HANDLE spinner = 0;
    LARGE_INTEGER begun;
    printf("hvnotice begin pid=%lu base=%llx bytes=%lx negative=%s form=3\n", GetCurrentProcessId(), (ULONG64)base, head->OptionalHeader.SizeOfImage, negative);
    read_file();
    own_pages();
    data = VirtualAlloc(0, PAGE, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    nobody = VirtualAlloc(0, PAGE, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
    string = VirtualAlloc(0, STRING, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    b.ready = CreateEventW(0, FALSE, FALSE, 0);
    b.go = CreateEventW(0, FALSE, FALSE, 0);
    b.done = CreateEventW(0, FALSE, FALSE, 0);
    b.leave = CreateEventW(0, FALSE, FALSE, 0);
    if (!data || !nobody || !string || !b.ready || !b.go || !b.done || !b.leave || !AddVectoredExceptionHandler(1, on_exception)) missing("memory");
    memcpy(data, site_begin, PAGE);
    printf("place=site address=%llx\nplace=fault address=%llx\nplace=ran address=%llx\nplace=data address=%llx\n", (ULONG64)(ULONG_PTR)site_site,
           (ULONG64)(ULONG_PTR)site_fault, (ULONG64)(ULONG_PTR)ran_site, (ULONG64)(ULONG_PTR)data);
    processors();
    printf("hvnotice ready\n");
    fflush(stdout);
    while (fgets(line, sizeof line, stdin)) {
        const char *done = 0;
        unsigned n = 0;
        QueryPerformanceCounter(&begun);
        calls = faults = wrong = 0;
        if (sscanf(line, "bytes %u", &n) == 1 && n) {
            bytes(n);
            change();
            done = "bytes";
        } else if (sscanf(line, "breaks %15s %u", phase, &n) == 2 && n && breaks(phase, n)) {
            done = phase;
        } else if (sscanf(line, "times %u", &n) == 1 && n && n <= ROUNDS_MOST) {
            times(n);
            done = "times";
        } else if (sscanf(line, "frames %u", &n) == 1 && n) {
            frames(n);
            done = "frames";
        } else if (!strncmp(line, "spin ", 5)) {
            InterlockedExchange(&spinning, line[5] == '1');
            if (spinning && !spinner) spinner = CreateThread(0, 0, spin, 0, 0, 0);
            else if (!spinning && spinner) {
                WaitForSingleObject(spinner, INFINITE);
                CloseHandle(spinner);
                spinner = 0;
            }
            printf("spin=%d\n", spinner != 0);
        } else if (!strncmp(line, "end", 3)) {
            break;
        } else {
            printf("hvnotice-v1 result=BAD order=%s", line);
            return 1;
        }
        if (done) printf("done=%s calls=%llu faults=%llu results_wrong=%llu strays=%ld ms=%.1f\n", done, calls, faults, wrong,
                         InterlockedExchange(&strays, 0), ms_since(begun));
        fflush(stdout);
    }
    printf("hvnotice-v1 result=DONE\n");
    return 0;
}
