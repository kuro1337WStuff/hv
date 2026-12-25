/* hvpairs.c - a program that knows nothing of a hypervisor and whose pages belong together at every moment:
 * several threads change all of them again and again. `copy` of lab\hvorder.py fetches them, and --check says
 * whether what came is of one moment.
 *
 * Usage: hvpairs.exe [--seconds N] [--threads N] [--pages N] [--seed N] [--at ADDRESS]
 *        hvpairs.exe [--seed N] --check FILE
 *   --seconds N   how long it runs, 1 to 86400; 600 without it
 *   --threads N   1 to 16; 4 without it
 *   --pages N     2 to 4096; 64 without it
 *   --seed N      0 to 255; 1 without it. The pages of programs with different seeds have different bytes
 *   --at ADDRESS  where the pages are to be, so that two copies have them at the same address; without it
 *                 Windows chooses
 *   --check       runs nothing: FILE has the pages one after the other, as part-1.bin of `copy` does if the
 *                 range is that of the pages
 *
 * What belongs together. Each page has a number of four bytes at its start and one at its end, and in between
 * bytes that depend on the seed and the page. A round, under a lock, writes the next number from the start of the
 * first page to the end of the last one. Where two pages meet, one store of eight bytes writes the end of the one
 * and the start of the other. So at every moment both sides of such a border are equal, the numbers never rise
 * from one page to the next, and the first is at most one more than the last. Pages of two moments do not keep
 * that: hundreds of rounds lie between them. The pages are locked in memory, so none is in the page file.
 *
 * Lines: `hvpairs begin pid= seed= at= pages= threads=`, one `hvpairs rounds=` every ten seconds, and at the end
 * `hvpairs-v1 result=DONE rounds= least=`, where `least` is how many rounds the thread with the fewest has made.
 * --check: `hvpairs-check result=ONE-MOMENT pages= first= last=`, the numbers at both ends, or result=WRONG with
 * the first page that is not as it has to be, and why.
 * Exit code: 0; 1 for a bad argument, no memory, a file that cannot be read, or result=WRONG. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { Page = 0x1000, PagesMost = 4096, ThreadsMost = 16 };

static unsigned char *memory;
static unsigned pages = 64;
static volatile long lock, over;
static unsigned long rounds; /* under the lock */
static LONG64 ran[ThreadsMost];

static unsigned char filler(long seed, unsigned page, unsigned i)
{
    return (unsigned char)(i * 7 + (i >> 8) * 3 + page * 13 + (page >> 8) * 5 + seed * 29 + 1);
}
/** Number `n` of pages + 1: at the start of page n, and at the end of the one before. */
static void put_number(unsigned n, unsigned long value)
{
    unsigned char *const at = memory + (size_t)Page * n;
    if (!n) *(volatile unsigned long *)at = value;
    else if (n == pages) *(volatile unsigned long *)(at - 4) = value;
    else *(volatile __unaligned unsigned long long *)(at - 4) = (unsigned long long)value << 32 | value; /* one instruction */
}
static DWORD WINAPI keep(void *which)
{
    LONG64 *const mine = &ran[(size_t)which];
    while (!over) {
        if (_InterlockedExchange(&lock, 1)) { SwitchToThread(); continue; }
        ++rounds;
        for (unsigned n = 0; n <= pages; ++n) put_number(n, rounds);
        _InterlockedExchange(&lock, 0);
        ++*mine;
        for (int i = 0; i < 100; ++i) _mm_pause(); /* it stays on a processor, where `find` meets it */
    }
    return 0;
}

static int wrong(unsigned page, const char *why)
{
    printf("hvpairs-check result=WRONG page=%u why=%s\n", page, why);
    return 1;
}
static int check(const char *path, long seed)
{
    static unsigned char page[Page];
    FILE *const file = fopen(path, "rb");
    unsigned long first = 0, last = 0, start, end;
    unsigned n = 0;
    size_t got;
    if (!file) { fprintf(stderr, "hvpairs: cannot open %s\n", path); return 1; }
    for (; (got = fread(page, 1, Page, file)) == Page; ++n) {
        memcpy(&start, page, 4);
        memcpy(&end, page + Page - 4, 4);
        for (unsigned i = 4; i < Page - 4; ++i) if (page[i] != filler(seed, n, i)) return wrong(n, "bytes");
        if (!n) first = start;
        else if (start != last) return wrong(n, "border");
        if (first - start > 1 || first - end > 1 || start - end > 1) return wrong(n, "moment");
        last = end;
    }
    if (got || ferror(file) || n < 2) return wrong(n, "length");
    fclose(file);
    printf("hvpairs-check result=ONE-MOMENT pages=%u first=%lu last=%lu\n", n, first, last);
    return 0;
}

int main(int argc, char **argv)
{
    HANDLE thread[ThreadsMost];
    const char *file = 0;
    long seconds = 600, threads = 4, count = 64, seed = 1;
    unsigned long long at = 0;
    for (int a = 1; a < argc; ++a) {
        char *end = "?";
        if (a + 1 < argc) {
            if (!strcmp(argv[a], "--seconds")) seconds = strtol(argv[++a], &end, 10);
            else if (!strcmp(argv[a], "--threads")) threads = strtol(argv[++a], &end, 10);
            else if (!strcmp(argv[a], "--pages")) count = strtol(argv[++a], &end, 10);
            else if (!strcmp(argv[a], "--seed")) seed = strtol(argv[++a], &end, 10);
            else if (!strcmp(argv[a], "--at")) at = strtoull(argv[++a], &end, 0);
            else if (!strcmp(argv[a], "--check")) { file = argv[++a]; end = ""; }
        }
        if (*end || seconds < 1 || seconds > 86400 || threads < 1 || threads > ThreadsMost || count < 2 || count > PagesMost ||
            seed < 0 || seed > 255) {
            fprintf(stderr, "hvpairs: bad argument %s\n", argv[a]);
            return 1;
        }
    }
    if (file) return check(file, seed);
    pages = (unsigned)count;
    const size_t bytes = (size_t)Page * pages;
    memory = VirtualAlloc((void *)at, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!memory || (at && memory != (unsigned char *)at) || !SetProcessWorkingSetSize(GetCurrentProcess(), bytes + 0x200000, bytes + 0x2000000) ||
        !VirtualLock(memory, bytes)) {
        fprintf(stderr, "hvpairs: no memory at %#llx: %lu\n", at, GetLastError());
        return 1;
    }
    for (unsigned n = 0; n < pages; ++n) for (unsigned i = 4; i < Page - 4; ++i) memory[(size_t)Page * n + i] = filler(seed, n, i);
    printf("hvpairs begin pid=%lu seed=%ld at=%p pages=%u threads=%ld\n", GetCurrentProcessId(), seed, (void *)memory, pages, threads);
    fflush(stdout);
    for (long i = 0; i < threads; ++i)
        if (!(thread[i] = CreateThread(0, 0, keep, (void *)(size_t)i, 0, 0))) { fprintf(stderr, "hvpairs: no thread: %lu\n", GetLastError()); return 1; }
    for (long s = 1; s <= seconds; ++s) {
        Sleep(1000);
        if (!(s % 10)) { printf("hvpairs rounds=%lu\n", *(volatile unsigned long *)&rounds); fflush(stdout); }
    }
    over = 1;
    WaitForMultipleObjects((DWORD)threads, thread, TRUE, INFINITE);
    LONG64 least = ran[0], sum = 0;
    for (long i = 0; i < threads; ++i) { sum += ran[i]; if (ran[i] < least) least = ran[i]; }
    const int good = least && (unsigned long)sum == rounds;
    printf("hvpairs-v1 result=%s rounds=%lu least=%lld\n", good ? "DONE" : "WRONG", rounds, least);
    return !good;
}
