/* Trial 279: executes at CPL 3, in the Windows guest, what the virtual CPU does
 * not offer: RSM, RDPRU, MONITORX, MWAITX, and CPUID of leaves outside
 * 0000_xxxxh, 4000_xxxxh and 8000_xxxxh.
 *
 * usage: user_absent.exe <log file>
 *
 * Each instruction runs ROUNDS times from a stub without unwind data, which
 * Windows treats as a leaf function. Expected under the changed hypervisor:
 * STATUS_ILLEGAL_INSTRUCTION every time, with the instruction itself as the
 * exception address, and zero in all four CPUID registers. A processor or
 * hypervisor that offers an instruction completes it instead ("done"); that
 * is reported, not judged, so the same program can run without the hypervisor.
 *
 * The log is appended to, one ABSENT_RUN line per run, and every line is
 * committed to the disk before the next case starts, because the run of the
 * hypervisor ends with the virtual machine being switched off. */
#include <windows.h>
#include <intrin.h>
#include <io.h>
#include <stdio.h>
#include <string.h>

enum { ROUNDS = 1000, STUB = 64, SITE = 7 };
typedef void (*Code)(void *rax);

static const struct { const char *name; unsigned char insn[3]; unsigned bytes; } cases[] = {
    { "RSM",      { 0x0f, 0xaa, 0x00 }, 2 },
    { "RDPRU",    { 0x0f, 0x01, 0xfd }, 3 },
    { "MONITORX", { 0x0f, 0x01, 0xfa }, 3 },
    { "MWAITX",   { 0x0f, 0x01, 0xfb }, 3 },
};
static const unsigned leaves[] = { 0x00010000u, 0x20000000u, 0x40010000u, 0x80860000u, 0xc0000000u, 0xffffffffu };

static void commit(FILE *log) { fflush(log); _commit(_fileno(log)); }

static DWORD seen_code;
static void *seen_at;
static int note(EXCEPTION_POINTERS *e)
{
    seen_code = e->ExceptionRecord->ExceptionCode;
    seen_at = e->ExceptionRecord->ExceptionAddress;
    return EXCEPTION_EXECUTE_HANDLER;
}
static int raises(Code code, void *rax)
{
    __try { code(rax); return 0; }
    __except (note(GetExceptionInformation())) { return 1; }
}

int main(int argc, char **argv)
{
    static __declspec(align(64)) volatile long watched[16];
    int r[4], all = 1;
    if (argc != 2) return 2;
    FILE *log = fopen(argv[1], "a");
    unsigned char *page = VirtualAlloc(0, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!log || !page) return 3;
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        /* mov rax,rcx; xor ecx,ecx; xor edx,edx; <instruction>; ret */
        static const unsigned char head[SITE] = { 0x48, 0x89, 0xc8, 0x31, 0xc9, 0x31, 0xd2 };
        unsigned char *stub = page + i * STUB;
        memcpy(stub, head, SITE);
        memcpy(stub + SITE, cases[i].insn, cases[i].bytes);
        stub[SITE + cases[i].bytes] = 0xc3;
    }
    DWORD old;
    if (!VirtualProtect(page, 4096, PAGE_EXECUTE_READ, &old)) return 4;

    CONTEXT context;
    RtlCaptureContext(&context); /* SegCs: its low two bits are the CPL */
    SYSTEMTIME now;
    GetSystemTime(&now);
    fprintf(log, "ABSENT_RUN v=2 utc=%04u-%02u-%02uT%02u:%02u:%02uZ uptime_ms=%llu", now.wYear, now.wMonth, now.wDay,
            now.wHour, now.wMinute, now.wSecond, GetTickCount64());
    __cpuid(r, 0);
    fprintf(log, " rounds=%d vendor=%.4s%.4s%.4s", ROUNDS, (char *)&r[1], (char *)&r[3], (char *)&r[2]);
    __cpuid(r, 0x40000000);
    fprintf(log, " hv=%.4s%.4s%.4s cs=%04x\n", (char *)&r[1], (char *)&r[2], (char *)&r[3], context.SegCs);
    commit(log);

    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        unsigned char *stub = page + i * STUB;
        void *rax = i == 2 ? (void *)watched : 0;
        unsigned ud = 0, done = 0, other = 0, wrong_at = 0;
        fprintf(log, "ABSENT_START %s\n", cases[i].name);
        commit(log);
        for (unsigned n = 0; n < ROUNDS; ++n) {
            if (!raises((Code)(void *)stub, rax)) { ++done; continue; }
            if (seen_code == (DWORD)STATUS_ILLEGAL_INSTRUCTION) ++ud; else ++other;
            if (seen_at != stub + SITE) ++wrong_at;
        }
        all &= ud == ROUNDS && !wrong_at;
        fprintf(log, "ABSENT %s ud=%u done=%u other=%u last=%08lx wrong_at=%u\n", cases[i].name, ud, done, other,
                other ? seen_code : 0ul, wrong_at);
        commit(log);
    }
    for (unsigned i = 0; i < sizeof leaves / sizeof leaves[0]; ++i) {
        unsigned nonzero = 0;
        fprintf(log, "CPUID_START %08x\n", leaves[i]);
        commit(log);
        for (unsigned n = 0; n < ROUNDS; ++n) {
            __cpuidex(r, (int)leaves[i], (int)(n & 3));
            nonzero += (r[0] | r[1] | r[2] | r[3]) != 0;
        }
        all &= !nonzero;
        fprintf(log, "CPUID %08x nonzero=%u last=%08x:%08x:%08x:%08x\n", leaves[i], nonzero,
                (unsigned)r[0], (unsigned)r[1], (unsigned)r[2], (unsigned)r[3]);
        commit(log);
    }
    fprintf(log, "ABSENT_END as_expected_under_hv=%d\n", all);
    commit(log);
    fclose(log);
    return 0;
}
