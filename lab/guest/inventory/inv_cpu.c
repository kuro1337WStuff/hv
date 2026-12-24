/** @file
 * What a program can ask the processor: every CPUID leaf, the registers user mode may read, and which exception each
 * instruction raises that belongs to the kernel or to a hypervisor. Everything runs on every processor, twice.
 *
 * Instructions run as a few bytes in a page of their own through inv_run(). A vectored handler records the exception
 * and continues behind the call, so one probe cannot end the program.
 *
 * `insn32.*` are the same questions of a 32-bit program: the code runs in compatibility mode, behind a far call to the
 * code segment that Windows has for such programs. Code, data and stack lie below 4 GiB for it.
 *
 * An exception is written `exc:<code>:at:<offset>:rf:<0|1>[:p:<first>,<second>]`. The code is what Windows makes of
 * the processor's exception: C000001Dh of \#UD, C0000096h or C0000005h of \#GP, 80000004h of \#DB, 80000003h of \#BP.
 * The offset counts from the first byte of the instruction, RF is bit 16 of the flags the exception saved.
 */
#include "inventory.h"

#include <intrin.h>
#include <string.h>

#define FLAG_TF 0x100u
#define FLAG_RF 0x10000u

enum { CodeBytes = 32, CodePage = 4096, Steps = 8, Passes = 2 };
enum { Plain, Stepping, Watching };

/** What the handler saw in the last inv_try() of this thread. */
typedef struct {
    int active;
    int mode;          /**< Plain; Stepping: #DB is recorded and stepping goes on; Watching: #DB is recorded and ends the breakpoint */
    const BYTE *code;
    unsigned size;     /**< without the RET */
    InvRegs *regs;
    DWORD exception;   /**< 0: the code came to its RET */
    UINT64 at, parameter[2];
    unsigned parameters, rf;
    unsigned steps;
    UINT64 step_at[Steps], step_dr6[Steps];
} Probe;

static __declspec(thread) Probe probe;
static BYTE *code_page;
static BYTE *data_page; /**< writable, zero, for instructions that take an address */
static BYTE *low;       /**< below 2 GiB: at LowEnter the way to 32-bit code, at LowCode that code, then data and stack */

enum { LowEnter = 0, LowRsp = 0x40, LowGate = 0x48, LowSs = 0x50, LowCode = 0x1000, LowData = 0x2000, LowSize = 0x20000 };
/** Windows' code segments for user mode: 64-bit and 32-bit programs. */
enum { Cs64 = 0x33, Cs32 = 0x23 };

static LONG CALLBACK on_exception(EXCEPTION_POINTERS *x)
{
    Probe *p = &probe;
    CONTEXT *c = x->ContextRecord;
    const EXCEPTION_RECORD *e = x->ExceptionRecord;
    const UINT64 at = (UINT64)e->ExceptionAddress - (UINT64)p->code;
    if (!p->active) return EXCEPTION_CONTINUE_SEARCH;
    if (e->ExceptionCode == EXCEPTION_SINGLE_STEP && p->mode != Plain) {
        if (p->steps < Steps) {
            p->step_at[p->steps] = at;
            p->step_dr6[p->steps] = c->Dr6;
        }
        ++p->steps;
        if (p->mode == Stepping && at < p->size && p->steps < Steps) c->EFlags |= FLAG_TF;
        else c->EFlags &= ~FLAG_TF;
        if (p->mode == Watching) c->Dr7 = 0;
        c->Dr6 = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    p->active = 0;
    p->exception = e->ExceptionCode;
    p->at = at;
    p->rf = !!(c->EFlags & FLAG_RF);
    p->parameters = e->NumberParameters < 2 ? e->NumberParameters : 2;
    for (unsigned i = 0; i < p->parameters; ++i) p->parameter[i] = e->ExceptionInformation[i];
    c->EFlags &= ~FLAG_TF;
    c->SegCs = Cs64;
    c->Rip = (UINT64)inv_run_back;
    c->Rsp = p->regs->rsp;
    return EXCEPTION_CONTINUE_EXECUTION;
}

const void *inv_code(const BYTE *bytes, unsigned size)
{
    static unsigned used;
    BYTE *at;
    if (!code_page) {
        code_page = VirtualAlloc(NULL, CodePage, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        data_page = VirtualAlloc(NULL, CodePage, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!code_page || !data_page || !AddVectoredExceptionHandler(1, on_exception)) {
            fputs("inventory: no page for code\n", stderr);
            exit(1);
        }
    }
    at = code_page + used;
    used = (used + CodeBytes) % CodePage;
    memcpy(at, bytes, size);
    at[size] = 0xc3;
    FlushInstructionCache(GetCurrentProcess(), at, CodeBytes);
    return at;
}

/** Prepares the way to 32-bit code. @return 0 if there is no room below 2 GiB.
 *
 * SS is loaded anew on it. Without that the far call faults most of the time if a system call was made before, as when
 * the program goes to another processor. SYSRET sets the selector of SS and leaves base, limit and attributes as they were
 * (APM vol. 3, 24594 Rev. 3.39, pp. 495-496, PDF pp. 1821-1822), which would explain it. */
static int low_open(void)
{
    for (UINT64 at = 0x10000000; at < 0x70000000 && !low; at += 0x100000)
        low = VirtualAlloc((void *)at, LowSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!low) return 0;
    const UINT32 base = (UINT32)(UINT_PTR)low, saved = base + LowRsp, gate = base + LowGate, stack = base + LowSize - 0x100;
    const UINT32 target = base + LowCode, ss = base + LowSs;
    const UINT16 selector = Cs32;
    BYTE *p = low + LowEnter;
    memcpy(p, "\x48\x89\x24\x25", 4); memcpy(p + 4, &saved, 4);       /* MOV [saved], RSP */
    memcpy(p + 8, "\x8c\x14\x25", 3); memcpy(p + 11, &ss, 4);         /* MOV [ss], SS */
    memcpy(p + 15, "\x8e\x14\x25", 3); memcpy(p + 18, &ss, 4);        /* MOV SS, [ss] */
    memcpy(p + 22, "\x48\xc7\xc4", 3); memcpy(p + 25, &stack, 4);     /* MOV RSP, stack */
    memcpy(p + 29, "\xff\x1c\x25", 3); memcpy(p + 32, &gate, 4);      /* CALL FAR [gate] */
    memcpy(p + 36, "\x48\x8b\x24\x25", 4); memcpy(p + 40, &saved, 4); /* MOV RSP, [saved] */
    p[44] = 0xc3;
    memcpy(low + LowGate, &target, 4);
    memcpy(low + LowGate + 4, &selector, 2);
    FlushInstructionCache(GetCurrentProcess(), low, LowSize);
    return 1;
}

/** Puts 32-bit code behind the gate, with a far return. It replaces the last one. */
static const void *code32(const BYTE *bytes, unsigned size)
{
    memcpy(low + LowCode, bytes, size);
    low[LowCode + size] = 0xcb;
    FlushInstructionCache(GetCurrentProcess(), low + LowCode, CodeBytes);
    return low + LowCode;
}

/** Calls @p enter, which is the code itself or leads to it. Offsets are counted from @p code. */
static DWORD run_by(const void *enter, const void *code, unsigned size, int mode, InvRegs *r)
{
    memset(&probe, 0, sizeof probe);
    probe.code = code;
    probe.size = size;
    probe.mode = mode;
    probe.regs = r;
    probe.active = 1;
    inv_run(enter, r);
    probe.active = 0;
    return probe.exception;
}

static DWORD run(const void *code, unsigned size, int mode, InvRegs *r)
{
    return run_by(code, code, size, mode, r);
}

DWORD inv_try(const void *code, InvRegs *r)
{
    return run(code, 0, Plain, r);
}

static int exception_text(char *to, size_t room)
{
    int n = snprintf(to, room, "exc:%08lX:at:%llX:rf:%u", probe.exception, probe.at, probe.rf);
    for (unsigned i = 0; i < probe.parameters; ++i)
        n += snprintf(to + n, room - n, "%s%llX", i ? "," : ":p:", probe.parameter[i]);
    return n;
}

/* ---- CPUID ---- */

typedef struct {
    UINT32 leaf, sub;
} Leaf;

enum { SubLeaves = 64, LeafRange = 256, MostLeaves = 2 * LeafRange * SubLeaves + LeafRange + 64 };

/** Every leaf up to the largest of its range with 64 subleaves, the range of hypervisors, and leaves outside of all. */
static unsigned leaves(Leaf *to)
{
    static const UINT32 outside[] = {0x20000000, 0x3fffffff, 0x40000100, 0x40010000, 0x7fffffff, 0x8ffffffe, 0x8fffffff,
                                     0xc0000000, 0xc0000001, 0xffffffff};
    static const UINT32 ranges[] = {0, 0x80000000};
    unsigned n = 0;
    for (unsigned range = 0; range < _countof(ranges); ++range) {
        const UINT32 base = ranges[range];
        int max[4];
        __cpuidex(max, (int)base, 0);
        UINT32 count = (UINT32)max[0] < base ? 1 : (UINT32)max[0] - base + 1;
        if (count > LeafRange - 2) count = LeafRange - 2;
        for (UINT32 i = 0; i < count; ++i)
            for (UINT32 sub = 0; sub < SubLeaves; ++sub) to[n++] = (Leaf){base + i, sub};
        to[n++] = (Leaf){base + count, 0};
        to[n++] = (Leaf){base + count + 1, 0};
    }
    for (UINT32 i = 0; i < LeafRange; ++i) to[n++] = (Leaf){0x40000000 + i, 0};
    for (unsigned i = 0; i < _countof(outside); ++i) to[n++] = (Leaf){outside[i], 0};
    return n;
}

/** Subleaf n is left out if it is on every processor what subleaf n-1 is there: most leaves have only one. */
static void cpuid_facts(void)
{
    typedef int Answer[4];
    Leaf *leaf = inv_zalloc(MostLeaves, sizeof *leaf);
    const unsigned n = leaves(leaf);
    const size_t row = (size_t)inv_cpus * Passes;
    Answer *all = inv_zalloc(n * row, sizeof *all);
    InvText *text = inv_zalloc(row, sizeof *text);
    for (unsigned pass = 0; pass < Passes; ++pass)
        for (unsigned cpu = 0; cpu < inv_cpus; ++cpu) {
            inv_pin(cpu);
            for (unsigned i = 0; i < n; ++i)
                __cpuidex(all[i * row + pass * inv_cpus + cpu], (int)leaf[i].leaf, (int)leaf[i].sub);
        }
    for (unsigned i = 0; i < n; ++i) {
        char key[40];
        if (leaf[i].sub && !memcmp(all + i * row, all + (i - 1) * row, row * sizeof *all)) continue;
        for (size_t j = 0; j < row; ++j) {
            const int *a = all[i * row + j];
            snprintf(text[j].text, sizeof text->text, "%08X,%08X,%08X,%08X", a[0], a[1], a[2], a[3]);
        }
        snprintf(key, sizeof key, "cpuid.%08X.%02X", leaf[i].leaf, leaf[i].sub);
        inv_emit(key, text, Passes);
    }
    free(text);
    free(all);
    free(leaf);
}

/* ---- Instructions ---- */

/** Which registers of an instruction that raised nothing are part of the fact. */
enum { Ran, Eax, EdxEax, Changed };

typedef struct {
    const char *name;
    BYTE size, bytes[16];
    BYTE show;
    UINT64 rax, rcx, rdx, rbx, r8, r10, r11;
} Insn;

/** RAX is replaced by the address of the data page. */
#define DATA 0xda7a00000000da7aull
/** The two questions our own hypervisor may answer: the call of firmware/ip_call.h, which is closed to user mode, and
 * the wire of firmware/stock_hypercall.h. The slot of RCX is one that no version assigns, so it is refused and opens
 * no session. */
#define CALL_KEY 0x4c4c414350495648ull
#define WIRE_ASK 0x4856523353454e54ull
#define WIRE_REFUSED_SLOT (0x3full << 58)

static const Insn insns[] = {
    {"vmrun", 3, {0x0f, 0x01, 0xd8}, Ran, DATA},
    {"vmload", 3, {0x0f, 0x01, 0xda}, Ran, DATA},
    {"vmsave", 3, {0x0f, 0x01, 0xdb}, Ran, DATA},
    {"stgi", 3, {0x0f, 0x01, 0xdc}, Ran},
    {"clgi", 3, {0x0f, 0x01, 0xdd}, Ran},
    {"skinit", 3, {0x0f, 0x01, 0xde}, Ran},
    {"invlpga", 3, {0x0f, 0x01, 0xdf}, Ran, DATA},
    {"vmmcall.zero", 3, {0x0f, 0x01, 0xd9}, Changed},
    {"vmmcall.ones", 3, {0x0f, 0x01, 0xd9}, Changed, ~0ull, ~0ull, ~0ull},
    {"vmmcall.call-key", 3, {0x0f, 0x01, 0xd9}, Changed, CALL_KEY, 2},
    {"vmmcall.wire", 3, {0x0f, 0x01, 0xd9}, Changed, 1, WIRE_REFUSED_SLOT, 1, 0, 5, WIRE_ASK, 1},
    {"vmmcall.wire-no-tag", 3, {0x0f, 0x01, 0xd9}, Changed, 1, WIRE_REFUSED_SLOT, 1, 0, 5, WIRE_ASK, 0},
    {"vmmcall.vmware", 3, {0x0f, 0x01, 0xd9}, Changed, 0x564d5868, 10, 0},
    {"vmmcall.locked", 4, {0xf0, 0x0f, 0x01, 0xd9}, Changed},
    {"vmmcall.15-bytes", 15, {0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x0f, 0x01, 0xd9}, Changed},
    {"vmmcall.16-bytes", 16, {0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x0f, 0x01, 0xd9}, Changed},
    {"vmgexit", 4, {0xf3, 0x0f, 0x01, 0xd9}, Changed},
    {"cpuid.wire", 2, {0x0f, 0xa2}, Changed, 1, WIRE_REFUSED_SLOT, 1, 0, 5, WIRE_ASK, 1},
    {"cpuid.locked", 3, {0xf0, 0x0f, 0xa2}, Ran},
    {"cpuid.15-bytes", 15, {0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x0f, 0xa2}, Eax},
    {"cpuid.16-bytes", 16, {0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x0f, 0xa2}, Eax},
    {"nop.15-bytes", 15, {0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x90}, Ran},
    {"nop.16-bytes", 16, {0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x90}, Ran},
    {"vmcall", 3, {0x0f, 0x01, 0xc1}, Changed},
    {"vmlaunch", 3, {0x0f, 0x01, 0xc2}, Ran},
    {"vmfunc", 3, {0x0f, 0x01, 0xd4}, Ran},
    {"vmread", 3, {0x0f, 0x78, 0xc0}, Ran},
    {"tdcall", 4, {0x66, 0x0f, 0x01, 0xcc}, Ran},
    {"enclu", 3, {0x0f, 0x01, 0xd7}, Ran},
    {"getsec", 2, {0x0f, 0x37}, Ran},
    {"rdpru.mperf", 3, {0x0f, 0x01, 0xfd}, Ran, 0, 0},
    {"rdpru.aperf", 3, {0x0f, 0x01, 0xfd}, Ran, 0, 1},
    {"rdpru.2", 3, {0x0f, 0x01, 0xfd}, EdxEax, 0, 2},
    {"rdpru.ffffffff", 3, {0x0f, 0x01, 0xfd}, EdxEax, 0, 0xffffffff},
    {"rdpmc.0", 2, {0x0f, 0x33}, Ran, 0, 0},
    {"rdpmc.4", 2, {0x0f, 0x33}, Ran, 0, 4},
    {"rdpmc.6", 2, {0x0f, 0x33}, Ran, 0, 6},
    {"rdpmc.10", 2, {0x0f, 0x33}, Ran, 0, 10},
    {"rdpmc.ffffffff", 2, {0x0f, 0x33}, Ran, 0, 0xffffffff},
    {"invlpgb", 3, {0x0f, 0x01, 0xfe}, Ran, DATA},
    {"tlbsync", 3, {0x0f, 0x01, 0xff}, Ran},
    {"pvalidate", 4, {0xf2, 0x0f, 0x01, 0xff}, Ran, DATA},
    {"rmpadjust", 4, {0xf3, 0x0f, 0x01, 0xfe}, Ran, DATA},
    {"invpcid", 5, {0x66, 0x0f, 0x38, 0x82, 0x07}, Ran},
    {"invlpg", 3, {0x0f, 0x01, 0x3f}, Ran},
    {"ud0", 3, {0x0f, 0xff, 0xc0}, Ran},
    {"ud1", 3, {0x0f, 0xb9, 0xc0}, Ran},
    {"ud2", 2, {0x0f, 0x0b}, Ran},
    {"icebp", 1, {0xf1}, Ran},
    {"int1", 2, {0xcd, 0x01}, Ran},
    {"int3", 1, {0xcc}, Ran},
    {"int-2d", 3, {0xcd, 0x2d, 0x90}, Ran},
    {"int-ff", 2, {0xcd, 0xff}, Ran},
    {"hlt", 1, {0xf4}, Ran},
    {"cli", 1, {0xfa}, Ran},
    {"clts", 2, {0x0f, 0x06}, Ran},
    {"invd", 2, {0x0f, 0x08}, Ran},
    {"wbinvd", 2, {0x0f, 0x09}, Ran},
    {"swapgs", 3, {0x0f, 0x01, 0xf8}, Ran},
    {"sysret", 3, {0x48, 0x0f, 0x07}, Ran},
    {"rsm", 2, {0x0f, 0xaa}, Ran},
    {"rdmsr.efer", 2, {0x0f, 0x32}, EdxEax, 0, 0xc0000080},
    {"rdmsr.40000000", 2, {0x0f, 0x32}, EdxEax, 0, 0x40000000},
    {"wrmsr.40000000", 2, {0x0f, 0x30}, Ran, 0, 0x40000000},
    {"xsetbv", 3, {0x0f, 0x01, 0xd1}, Ran, 1},
    {"mov-from-cr0", 3, {0x0f, 0x20, 0xc0}, Ran},
    {"mov-from-cr8", 4, {0x44, 0x0f, 0x20, 0xc0}, Ran},
    {"mov-from-dr0", 3, {0x0f, 0x21, 0xc0}, Ran},
    {"mov-from-dr4", 3, {0x0f, 0x21, 0xe0}, Ran},
    {"mov-from-dr6", 3, {0x0f, 0x21, 0xf0}, Ran},
    {"mov-from-dr7", 3, {0x0f, 0x21, 0xf8}, Ran},
    {"mov-to-dr7", 3, {0x0f, 0x23, 0xf8}, Ran, 0x400},
    {"in.vmware-port", 1, {0xed}, Changed, 0x564d5868, 10, 0x5658},
    {"in.80", 1, {0xec}, Ran, 0, 0, 0x80},
    {"monitor", 3, {0x0f, 0x01, 0xc8}, Ran, DATA},
    {"mwait", 3, {0x0f, 0x01, 0xc9}, Ran},
    {"monitorx", 3, {0x0f, 0x01, 0xfa}, Ran, DATA},
    {"clzero", 3, {0x0f, 0x01, 0xfc}, Ran, DATA},
    {"mcommit", 4, {0xf3, 0x0f, 0x01, 0xfa}, Ran},
    {"rdpkru", 3, {0x0f, 0x01, 0xee}, EdxEax},
    {"rdrand", 3, {0x0f, 0xc7, 0xf0}, Ran},
    {"rdseed", 3, {0x0f, 0xc7, 0xf8}, Ran},
    {"rdtsc", 2, {0x0f, 0x31}, Ran},
    {"rdtscp", 3, {0x0f, 0x01, 0xf9}, Ran},
    {"rdpid", 4, {0xf3, 0x0f, 0xc7, 0xf8}, Eax},
    {"xgetbv.0", 3, {0x0f, 0x01, 0xd0}, EdxEax, 0, 0},
    {"xgetbv.1", 3, {0x0f, 0x01, 0xd0}, Ran, 0, 1}, /* XINUSE changes while the program runs */
    {"xgetbv.2", 3, {0x0f, 0x01, 0xd0}, EdxEax, 0, 2},
    {"smsw", 4, {0x48, 0x0f, 0x01, 0xe0}, Eax},
    {"sldt", 3, {0x0f, 0x00, 0xc0}, Eax},
    {"str", 3, {0x0f, 0x00, 0xc8}, Eax},
    {"lsl.53", 3, {0x0f, 0x03, 0xc1}, Eax, 0, 0x53},
};

/** For 32-bit code: no byte 40h to 4Fh in front, which is an instruction of its own there. */
static const Insn insns32[] = {
    {"cpuid.0", 2, {0x0f, 0xa2}, Changed, 0},
    {"cpuid.1", 2, {0x0f, 0xa2}, Changed, 1},
    {"cpuid.40000000", 2, {0x0f, 0xa2}, Changed, 0x40000000},
    {"cpuid.80000001", 2, {0x0f, 0xa2}, Changed, 0x80000001},
    {"cpuid.8000000a", 2, {0x0f, 0xa2}, Changed, 0x8000000a},
    {"cpuid.locked", 3, {0xf0, 0x0f, 0xa2}, Ran},
    {"vmrun", 3, {0x0f, 0x01, 0xd8}, Ran, DATA},
    {"vmload", 3, {0x0f, 0x01, 0xda}, Ran, DATA},
    {"vmsave", 3, {0x0f, 0x01, 0xdb}, Ran, DATA},
    {"stgi", 3, {0x0f, 0x01, 0xdc}, Ran},
    {"clgi", 3, {0x0f, 0x01, 0xdd}, Ran},
    {"skinit", 3, {0x0f, 0x01, 0xde}, Ran},
    {"invlpga", 3, {0x0f, 0x01, 0xdf}, Ran, DATA},
    {"vmmcall.zero", 3, {0x0f, 0x01, 0xd9}, Changed},
    {"vmmcall.ones", 3, {0x0f, 0x01, 0xd9}, Changed, 0xffffffff, 0xffffffff, 0xffffffff},
    {"vmmcall.vmware", 3, {0x0f, 0x01, 0xd9}, Changed, 0x564d5868, 10, 0},
    {"vmmcall.locked", 4, {0xf0, 0x0f, 0x01, 0xd9}, Changed},
    {"vmmcall.15-bytes", 15, {0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x0f, 0x01, 0xd9}, Changed},
    {"vmmcall.16-bytes", 16, {0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x2e, 0x0f, 0x01, 0xd9}, Changed},
    {"vmgexit", 4, {0xf3, 0x0f, 0x01, 0xd9}, Changed},
    {"vmcall", 3, {0x0f, 0x01, 0xc1}, Changed},
    {"ud0", 3, {0x0f, 0xff, 0xc0}, Ran},
    {"ud1", 3, {0x0f, 0xb9, 0xc0}, Ran},
    {"ud2", 2, {0x0f, 0x0b}, Ran},
    {"rdtsc", 2, {0x0f, 0x31}, Ran},
    {"rdtscp", 3, {0x0f, 0x01, 0xf9}, Ran},
    {"rdpru.aperf", 3, {0x0f, 0x01, 0xfd}, Ran, 0, 1},
    {"rdpmc.0", 2, {0x0f, 0x33}, Ran, 0, 0},
    {"xgetbv.0", 3, {0x0f, 0x01, 0xd0}, EdxEax, 0, 0},
    {"in.vmware-port", 1, {0xed}, Changed, 0x564d5868, 10, 0x5658},
    {"hlt", 1, {0xf4}, Ran},
};

/** @p narrow: 32-bit code has the first eight registers and of each the low half; the rest is undefined behind it. */
static void registers_text(char *to, size_t room, const Insn *i, const InvRegs *was, const InvRegs *is, int narrow)
{
    const UINT64 mask = narrow ? 0xffffffff : ~0ull;
    static const char *const name[] = {"rax", "rbx", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
    int n = snprintf(to, room, "ran");
    if (i->show == Eax) snprintf(to + n, room - n, ":%08X", (UINT32)is->rax);
    if (i->show == EdxEax) snprintf(to + n, room - n, ":%08X%08X", (UINT32)is->rdx, (UINT32)is->rax);
    if (i->show != Changed) return;
    for (unsigned r = 0; r < (narrow ? 6u : _countof(name)); ++r)
        if (((&was->rax)[r] ^ (&is->rax)[r]) & mask) n += snprintf(to + n, room - n, ":%s:%llX", name[r], (&is->rax)[r] & mask);
}

/** @param narrow run them as 32-bit code. */
static void instruction_facts(const char *prefix, const Insn *insn, unsigned count, int narrow)
{
    const size_t row = (size_t)inv_cpus * Passes;
    BYTE *data = narrow ? low + LowData : data_page;
    InvText *text = inv_zalloc(row * count, sizeof *text);
    for (unsigned pass = 0; pass < Passes; ++pass)
        for (unsigned k = 0; k < count; ++k) {
            const Insn *i = insn + k;
            const void *code = narrow ? code32(i->bytes, i->size) : inv_code(i->bytes, i->size);
            if (!pass) inv_at(i->name);
            for (unsigned cpu = 0; cpu < inv_cpus; ++cpu) {
                char *to = text[k * row + pass * inv_cpus + cpu].text;
                InvRegs r = {i->rax, i->rbx, i->rcx, i->rdx};
                r.rdi = (UINT64)data;
                r.r8 = i->r8;
                r.r10 = i->r10;
                r.r11 = i->r11;
                if (r.rax == DATA) r.rax = (UINT64)data;
                const InvRegs was = r;
                inv_pin(cpu);
                if (run_by(narrow ? low + LowEnter : code, code, 0, Plain, &r)) exception_text(to, sizeof text->text);
                else registers_text(to, sizeof text->text, i, &was, &r, narrow);
            }
        }
    for (unsigned k = 0; k < count; ++k) {
        char key[40];
        snprintf(key, sizeof key, "%s.%s", prefix, insn[k].name);
        inv_emit(key, text + k * row, Passes);
    }
    free(text);
}

/** SGDT and SIDT store ten bytes: the limit tells about the kernel or who emulates the instruction, the base about one
 * start of the machine. TSC_AUX comes with RDTSCP. */
static void table_facts(void)
{
    static const BYTE sgdt[] = {0x0f, 0x01, 0x07}, sidt[] = {0x0f, 0x01, 0x0f};
    static const char *const key[] = {"table.gdt.limit", "table.gdt.base", "table.idt.limit", "table.idt.base", "table.tsc-aux"};
    const size_t row = (size_t)inv_cpus * Passes;
    InvText *text = inv_zalloc(row * _countof(key), sizeof *text);
    const void *code[2];
    code[0] = inv_code(sgdt, sizeof sgdt);
    code[1] = inv_code(sidt, sizeof sidt);
    for (unsigned pass = 0; pass < Passes; ++pass)
        for (unsigned cpu = 0; cpu < inv_cpus; ++cpu) {
            const size_t at = pass * inv_cpus + cpu;
            unsigned aux;
            inv_pin(cpu);
            for (unsigned t = 0; t < 2; ++t) {
                InvRegs r = {0};
                char *limit = text[2 * t * row + at].text, *base = text[(2 * t + 1) * row + at].text;
                r.rdi = (UINT64)data_page;
                if (inv_try(code[t], &r)) {
                    exception_text(limit, sizeof text->text);
                    exception_text(base, sizeof text->text);
                } else {
                    UINT16 l;
                    UINT64 b;
                    memcpy(&l, data_page, sizeof l);
                    memcpy(&b, data_page + 2, sizeof b);
                    snprintf(limit, sizeof text->text, "%04X", l);
                    snprintf(base, sizeof text->text, "%016llX", b);
                }
            }
            __rdtscp(&aux);
            snprintf(text[4 * row + at].text, sizeof text->text, "%08X", aux);
        }
    for (unsigned k = 0; k < _countof(key); ++k) inv_emit(key[k], text + k * row, Passes);
    free(text);
}

/** Single step and breakpoints over instructions that a hypervisor may handle itself. One that moves RIP without
 * raising the trap lets it come an instruction late, or not at all. Each trap is `<offset>/<DR6>`, the offset counted
 * from the instruction under test. Windows shows a program 0 in DR6 for a plain step. */
static void step_facts(void)
{
    static const BYTE set_tf[] = {0x9c, 0x81, 0x0c, 0x24, 0x00, 0x01, 0x00, 0x00, 0x9d}; /* PUSHFQ; OR [RSP], 100h; POPFQ */
    static const struct {
        const char *name;
        BYTE size, bytes[4];
    } over[] = {{"nop", 1, {0x90}}, {"cpuid", 2, {0x0f, 0xa2}}, {"rdtsc", 2, {0x0f, 0x31}}, {"rdtscp", 3, {0x0f, 0x01, 0xf9}},
                {"xgetbv", 3, {0x0f, 0x01, 0xd0}}, {"vmmcall", 3, {0x0f, 0x01, 0xd9}}, {"ud2", 2, {0x0f, 0x0b}}};
    static const char *const kind[] = {"step", "break-behind", "watch-behind"};
    const size_t row = (size_t)inv_cpus * Passes;
    InvText *text = inv_zalloc(row, sizeof *text);
    for (unsigned k = 0; k < _countof(kind); ++k)
        for (unsigned o = 0; o < _countof(over); ++o) {
            BYTE bytes[CodeBytes];
            unsigned size = 0, first;
            char key[40];
            if (!k) {
                memcpy(bytes, set_tf, sizeof set_tf);
                size = sizeof set_tf;
            }
            first = size;
            memcpy(bytes + size, over[o].bytes, over[o].size);
            size += over[o].size;
            memcpy(bytes + size, "\xc6\x07\x01\x90\x90", 5); /* MOV BYTE [RDI], 1; NOP; NOP */
            size += 5;
            const BYTE *code = inv_code(bytes, size);
            for (unsigned at = 0; at < row; ++at) {
                CONTEXT c = {0};
                InvRegs r = {0};
                char *to = text[at].text;
                int n = 0;
                r.rdi = (UINT64)data_page;
                inv_pin(at % inv_cpus);
                c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                c.Dr0 = k == 1 ? (UINT64)code + first + over[o].size : (UINT64)data_page;
                c.Dr7 = k == 1 ? 1 : 1 | 1 << 16; /* local breakpoint 0: fetch, or a write of one byte */
                if (k && !SetThreadContext(GetCurrentThread(), &c)) {
                    snprintf(to, sizeof text->text, "error:%lu", GetLastError());
                    continue;
                }
                run(code, size, k ? Watching : Stepping, &r);
                if (k) {
                    c.Dr0 = c.Dr7 = 0;
                    SetThreadContext(GetCurrentThread(), &c);
                }
                n += snprintf(to, sizeof text->text, "traps:%u", probe.steps);
                for (unsigned s = 0; s < probe.steps && s < Steps; ++s)
                    n += snprintf(to + n, sizeof text->text - n, ":%lld/%llX", (INT64)(probe.step_at[s] - first), probe.step_dr6[s]);
                if (probe.exception)
                    snprintf(to + n, sizeof text->text - n, ":exc:%08lX:at:%lld", probe.exception, (INT64)(probe.at - first));
            }
            snprintf(key, sizeof key, "%s.%s", kind[k], over[o].name);
            inv_emit(key, text, Passes);
        }
    free(text);
}

void inv_cpu_facts(void)
{
    inv_line("fact", "cpus", "%u", inv_cpus);
    inv_line("fact", "cpu-groups", "%u", GetActiveProcessorGroupCount());
    inv_at("cpuid");
    cpuid_facts();
    instruction_facts("insn", insns, _countof(insns), 0);
    inv_at("32-bit code");
    if (low_open()) instruction_facts("insn32", insns32, _countof(insns32), 1);
    else inv_line("fact", "insn32", "error:%lu", GetLastError());
    inv_at("descriptor tables");
    table_facts();
    inv_at("single step");
    step_facts();
}
