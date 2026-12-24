/** @file
 * inventory.exe: what a program in Windows can ask about its machine, as text.
 *
 *     inventory.exe [--out FILE] [--as-user] [--com COMn] [--no-time]
 *
 * The same machine is asked without and with the hypervisor, several times each, and lab/inventory_compare.py prints
 * what differs. The program needs no installation and no driver. It runs with the rights it is started with;
 * --as-user starts it again with those of a normal user, for a logon that is elevated already. A source that refuses
 * an answer gives a line with the error, because the refusal is an answer too.
 *
 * Every line is `<kind> <key>=<value>`:
 *
 * | kind | meaning | compared |
 * |---|---|---|
 * | `fact` | one value, the same on every processor | yes |
 * | `cpu` | one value for each processor, separated by `|` | yes |
 * | `vary` | the value changed between two passes on one processor; the first one is shown | only that it varies |
 * | `time` | a measured cost, see inv_time.c, or the time the firmware took | never as equal |
 * | `meta` | about this run: revision, rights, logon, uptime. The last line is `meta end=complete` | no |
 *
 * The output holds serial numbers of the machine (SMBIOS, firmware variables), and its second line says so. It does not
 * belong into a repository.
 *
 * `meta logon` is `interactive` for a program of somebody at the desktop and `other` for one started over the network or
 * by a service. Windows refuses the second one WMI and the event logs if it is no administrator.
 *
 * Exit code: 0 the output is complete, 1 it could not be written or the start with other rights failed, 2 usage.
 */
#include "inventory.h"

#include <bcrypt.h>
#include <io.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <winsafer.h>

#ifndef INVENTORY_REV
#define INVENTORY_REV "unknown"
#endif

unsigned inv_cpus;
static FILE *out;

void *inv_zalloc(size_t count, size_t size)
{
    void *p = calloc(count, size);
    if (!p) {
        fputs("inventory: no memory\n", stderr);
        exit(1);
    }
    return p;
}

void inv_at(const char *what)
{
    fprintf(stderr, "inventory: %s\n", what);
    fflush(stderr);
}

static void head(const char *kind, const char *key)
{
    fprintf(out, "%s ", kind);
    for (; *key; ++key) fputc(*key == '=' ? '-' : (BYTE)*key <= ' ' ? '_' : *key, out);
    fputc('=', out);
}

void inv_line(const char *kind, const char *key, const char *format, ...)
{
    va_list args;
    char small[1024], *text = small;
    va_start(args, format);
    const int need = _vscprintf(format, args);
    va_end(args);
    if (need >= (int)sizeof small) text = inv_zalloc((size_t)need + 1, 1);
    va_start(args, format);
    vsnprintf(text, need < 0 ? 0 : (size_t)need + 1, format, args);
    va_end(args);
    head(kind, key);
    for (const char *p = text; need > 0 && *p; ++p) fputc((BYTE)*p < ' ' || *p == 0x7f ? '?' : *p, out);
    fputc('\n', out);
    if (text != small) free(text);
}

/** Writes the SHA-256 of the bytes as text, or the error of the call. */
static void hash_text(char to[65], const void *data, size_t size)
{
    BYTE hash[32];
    const NTSTATUS status = BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0, (PUCHAR)data, (ULONG)size, hash, sizeof hash);
    if (status) snprintf(to, 65, "error:%08lX", status);
    else for (unsigned i = 0; i < sizeof hash; ++i) snprintf(to + 2 * i, 3, "%02X", hash[i]);
}

void inv_bytes(const char *key, const void *data, size_t size, size_t most)
{
    const BYTE *p = data;
    if (size > most) {
        char hash[65];
        hash_text(hash, data, size);
        inv_line("fact", key, "bytes:%zu:sha256:%s", size, hash);
        return;
    }
    head("fact", key);
    for (size_t i = 0; i < size; ++i) fprintf(out, "%02X", p[i]);
    fputc('\n', out);
}

void inv_emit(const char *key, const InvText *v, unsigned passes)
{
    int by_time = 0, by_cpu = 0;
    for (unsigned cpu = 0; cpu < inv_cpus; ++cpu) {
        by_cpu |= strcmp(v[cpu].text, v[0].text);
        for (unsigned pass = 1; pass < passes; ++pass) by_time |= strcmp(v[pass * inv_cpus + cpu].text, v[cpu].text);
    }
    head(by_time ? "vary" : by_cpu ? "cpu" : "fact", key);
    fputs(v[0].text, out);
    for (unsigned cpu = 1; by_cpu && !by_time && cpu < inv_cpus; ++cpu) fprintf(out, "|%s", v[cpu].text);
    fputc('\n', out);
}

const char *inv_utf8(const wchar_t *wide)
{
    static char ring[8][InvUtf8Room];
    static unsigned turn;
    char *to = ring[turn++ % 8];
    const size_t all = wcslen(wide), n = all > 340 ? 340 : all; /* one UTF-16 unit is at most three bytes */
    const int got = WideCharToMultiByte(CP_UTF8, 0, wide, (int)n, to, 1023, NULL, NULL);
    to[got] = 0;
    if (all > n) {
        char hash[65];
        hash_text(hash, wide, all * sizeof *wide);
        snprintf(to + got, (size_t)(InvUtf8Room - got), ":cut:%zu:sha256:%s", all, hash);
    }
    return to;
}

void inv_pin(unsigned cpu)
{
    GROUP_AFFINITY to = {0};
    PROCESSOR_NUMBER now;
    WORD group = 0;
    unsigned number = cpu;
    while (number >= GetActiveProcessorCount(group)) number -= GetActiveProcessorCount(group++);
    to.Group = group;
    to.Mask = (KAFFINITY)1 << number;
    const BOOL set = SetThreadGroupAffinity(GetCurrentThread(), &to, NULL);
    GetCurrentProcessorNumberEx(&now);
    if (set && now.Group == group && now.Number == number) return;
    fprintf(stderr, "inventory: cannot run on processor %u\n", cpu);
    exit(1);
}

/** The integrity level of this process (RID of its mandatory label), 0 if it cannot be asked. */
static DWORD integrity(HANDLE token)
{
    union {
        TOKEN_MANDATORY_LABEL label;
        BYTE room[SECURITY_MAX_SID_SIZE + sizeof(TOKEN_MANDATORY_LABEL)];
    } u;
    DWORD got;
    if (!GetTokenInformation(token, TokenIntegrityLevel, &u, sizeof u, &got)) return 0;
    return *GetSidSubAuthority(u.label.Label.Sid, *GetSidSubAuthorityCount(u.label.Label.Sid) - 1u);
}

static void meta(void)
{
    HANDLE token;
    TOKEN_ELEVATION elevated = {0};
    DWORD got, level = 0;
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD sid_size = sizeof sid;
    BOOL member = FALSE, desktop = FALSE;
    SYSTEMTIME now;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        GetTokenInformation(token, TokenElevation, &elevated, sizeof elevated, &got);
        level = integrity(token);
        CloseHandle(token);
    }
    if (CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, sid, &sid_size)) CheckTokenMembership(NULL, sid, &member);
    sid_size = sizeof sid;
    if (CreateWellKnownSid(WinInteractiveSid, NULL, sid, &sid_size)) CheckTokenMembership(NULL, sid, &desktop);
    GetSystemTime(&now);
    inv_line("meta", "rev", "%s", INVENTORY_REV);
    inv_line("meta", "warning", "holds serial numbers and addresses that identify this machine; do not publish");
    /* Administrator in both senses: a token of Safer keeps "elevated" while the group and the level are gone. */
    inv_line("meta", "rights", "%s", member && level >= SECURITY_MANDATORY_HIGH_RID ? "admin" : "user");
    inv_line("meta", "logon", "%s", desktop ? "interactive" : "other");
    inv_line("meta", "token", "elevated:%lu:member:%d:integrity:%04lX", elevated.TokenIsElevated, member, level);
    inv_line("meta", "utc", "%04u-%02u-%02uT%02u:%02u:%02uZ", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
             now.wSecond);
    inv_line("meta", "uptime-s", "%llu", GetTickCount64() / 1000);
}

/** Starts this program again as a normal user: groups and privileges by Safer, integrity level medium. The child gets
 * the same handles and the same arguments without --as-user. @return its exit code, 1 if it could not be started. */
static int as_user(int argc, wchar_t **argv)
{
    SAFER_LEVEL_HANDLE safer;
    HANDLE token = NULL;
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD sid_size = sizeof sid, code = 1;
    TOKEN_MANDATORY_LABEL label = {{sid, SE_GROUP_INTEGRITY}};
    STARTUPINFOW start = {sizeof start};
    PROCESS_INFORMATION child;
    wchar_t self[MAX_PATH], line[2048];
    const DWORD self_size = GetModuleFileNameW(NULL, self, MAX_PATH);
    size_t used;
    if (!self_size || self_size >= MAX_PATH) return 1;
    used = (size_t)swprintf(line, _countof(line), L"\"%ls\"", self);
    for (int i = 1; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--as-user")) continue;
        const int n = swprintf(line + used, _countof(line) - used, L" \"%ls\"", argv[i]);
        if (n < 0) {
            fputs("inventory: --as-user: the arguments are too long\n", stderr);
            return 1;
        }
        used += (size_t)n;
    }
    start.dwFlags = STARTF_USESTDHANDLES;
    start.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    start.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    start.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    if (!SaferCreateLevel(SAFER_SCOPEID_USER, SAFER_LEVELID_NORMALUSER, SAFER_LEVEL_OPEN, &safer, NULL) ||
        !SaferComputeTokenFromLevel(safer, NULL, &token, 0, NULL) ||
        !CreateWellKnownSid(WinMediumLabelSid, NULL, sid, &sid_size) ||
        !SetTokenInformation(token, TokenIntegrityLevel, &label, sizeof label + sid_size) ||
        !CreateProcessAsUserW(token, self, line, NULL, NULL, TRUE, 0, NULL, NULL, &start, &child)) {
        fprintf(stderr, "inventory: --as-user failed with error %lu\n", GetLastError());
        return 1;
    }
    WaitForSingleObject(child.hProcess, INFINITE);
    GetExitCodeProcess(child.hProcess, &code);
    return (int)code;
}

/** Writes what is buffered through to the disk, so that a machine that stops in a later part leaves the earlier ones. */
static void settle(void)
{
    fflush(out);
    if (out != stdout) _commit(_fileno(out));
}

int wmain(int argc, wchar_t **argv)
{
    const wchar_t *file = NULL, *com = NULL;
    int times = 1, user = 0;
    for (int i = 1; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--out") && i + 1 < argc) file = argv[++i];
        else if (!wcscmp(argv[i], L"--com") && i + 1 < argc) com = argv[++i];
        else if (!wcscmp(argv[i], L"--no-time")) times = 0;
        else if (!wcscmp(argv[i], L"--as-user")) user = 1;
        else {
            fputs("usage: inventory.exe [--out FILE] [--as-user] [--com COMn] [--no-time]\n", stderr);
            return 2;
        }
    }
    if (user) return as_user(argc, argv);
    out = file ? _wfopen(file, L"wb") : stdout;
    if (!out) {
        fprintf(stderr, "inventory: cannot write %ls\n", file);
        return 1;
    }
    inv_cpus = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    meta();
    settle();
    inv_cpu_facts();
    settle();
    inv_windows_facts(com != NULL);
    if (com) inv_com_facts(com);
    settle();
    if (times) inv_times();
    inv_line("meta", "end", "complete");
    settle();
    if (ferror(out)) {
        fputs("inventory: the output is not complete\n", stderr);
        return 1;
    }
    return 0;
}
