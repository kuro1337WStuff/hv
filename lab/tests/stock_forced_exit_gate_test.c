/* Host test of the gates in firmware/stock_forced_exit.asm, assembled as the
 * image has them and run in user mode. The test plays the processor: it builds
 * the frame of a same-privilege interrupt (APM vol. 2, 24593 Rev. 3.46,
 * Figure 8-14, physical p. 748) and enters the gate with a known value in
 * every register.
 *
 * A gate whose saved RIP is in the window counts and returns there with IRETQ.
 * The window's instructions are privileged, so the first one faults at once,
 * and the exception handler sees every register as the gate left it. For a
 * RIP outside the window the gate calls StockFexitGateReport, here a function
 * that checks how it was called, and goes to L1Halt, or where StockDlFaultNext
 * points. The NMI gate also counts when it interrupts another gate that runs
 * for the window; where it returns to, this test puts an INT3. Any other NMI
 * goes to StockDlNmiNext, here an INT3 too.
 *
 * Not tested: the window itself (STGI, STI, CLI, CLGI), GIF, NMI masking and
 * when an interrupt is taken. From an x64 MSVC prompt at the checkout root:
 * ml64 /nologo /c /Fobuild\stock_forced_exit_gate.obj firmware\stock_forced_exit.asm
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_forced_exit_gate_test.c /Fobuild\stock_forced_exit_gate_test.obj /Febuild\stock_forced_exit_gate_test.exe /link build\stock_forced_exit_gate.obj */
#include <windows.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_forced_exit.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s (gate %u, RIP window%+lld)\n", __LINE__, #e, \
    gate_now, (long long)(rip_now - (uint64_t)StockDlW0)); return 1; } } while (0)

extern const uint64_t StockDlGateTargets[StockFexitGates];
extern const uint8_t StockDlW0[], StockDlW1[]; /* first and last saved RIP the gates accept */
extern const uint8_t StockDlC0[], StockDlC1[]; /* first and last saved RIP of an NMI inside a gate */
extern uint32_t StockDlReported;
extern uint64_t StockDlNmiNext, StockDlFaultNext;

static unsigned gate_now;
static uint64_t rip_now;

/* What the last gate did. */
static CONTEXT entered, left, home;
static int running, halted;
static unsigned reports;
static uint64_t report_vector, report_rip, report_window, report_stack, report_flags;

void StockFexitGateReport(uint64_t vector, uint64_t rip, uint64_t window)
{
    uint64_t *const back = _AddressOfReturnAddress();
    ++reports;
    report_vector = vector;
    report_rip = rip;
    report_window = window;
    report_stack = (uint64_t)back;
    report_flags = __readeflags();
    /* the shadow space belongs to the callee */
    for (unsigned i = 1; i <= 4; ++i) ((volatile uint64_t *)back)[i] = UINT64_C(0xdeaddeaddeaddead);
}

__declspec(noinline) void L1Halt(void)
{
    halted = 1;
    __debugbreak();
}

/* The first exception starts the gate, the next one is its end. */
static LONG CALLBACK on_exception(EXCEPTION_POINTERS *e)
{
    if (!running) {
        if (e->ExceptionRecord->ExceptionCode != EXCEPTION_BREAKPOINT) return EXCEPTION_CONTINUE_SEARCH;
        running = 1;
        home = *e->ContextRecord;
        home.Rip += 1; /* behind the INT3 */
        CONTEXT *c = e->ContextRecord;
        c->Rax = entered.Rax; c->Rbx = entered.Rbx; c->Rcx = entered.Rcx; c->Rdx = entered.Rdx;
        c->Rsi = entered.Rsi; c->Rdi = entered.Rdi; c->Rbp = entered.Rbp; c->Rsp = entered.Rsp;
        c->R8 = entered.R8; c->R9 = entered.R9; c->R10 = entered.R10; c->R11 = entered.R11;
        c->R12 = entered.R12; c->R13 = entered.R13; c->R14 = entered.R14; c->R15 = entered.R15;
        c->Rip = entered.Rip; c->EFlags = entered.EFlags;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    left = *e->ContextRecord;
    *e->ContextRecord = home;
    running = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

/** Enter gate `i` as if it had interrupted code at `rip` with RFLAGS `flags`,
 * on a stack whose RSP was `skew` bytes past a multiple of 16. Returns that
 * RSP. */
static __declspec(noinline) uint64_t enter(unsigned i, uint64_t rip, uint32_t flags, uint32_t gate_flags, unsigned skew,
                                           StockFexitCounts *counts)
{
    static __declspec(align(16)) uint8_t stack[1 << 16];
    const uint64_t rsp = (uint64_t)stack + sizeof stack - 256 + skew;
    uint64_t *top = (uint64_t *)(rsp & ~UINT64_C(15)); /* the processor aligns, p. 748 */
    CONTEXT here;
    RtlCaptureContext(&here); /* for the selectors */
    *--top = here.SegSs;
    *--top = rsp;
    *--top = flags;
    *--top = here.SegCs;
    *--top = rip;
    if (stock_fexit_gate_vector(i) == 30u) *--top = 1; /* #SX pushes an error code (p. 1050) */
    memset(&entered, 0, sizeof entered);
    entered.Rax = (uint64_t)counts;
    entered.Rbx = 0xb1; entered.Rcx = 0xc1; entered.Rdx = 0xd1; entered.Rsi = 0x51; entered.Rdi = 0xd2;
    entered.Rbp = 0xb2; entered.R8 = 8; entered.R9 = 9; entered.R10 = 10; entered.R11 = 11;
    entered.R12 = 12; entered.R13 = 13; entered.R14 = 14; entered.R15 = 15;
    entered.Rsp = (uint64_t)top;
    entered.Rip = StockDlGateTargets[i];
    entered.EFlags = gate_flags;
    gate_now = i; rip_now = rip;
    halted = 0; reports = 0;
    __debugbreak();
    return rsp;
}

static int registers_kept(void)
{
    return left.Rax == entered.Rax && left.Rbx == entered.Rbx && left.Rcx == entered.Rcx && left.Rdx == entered.Rdx &&
           left.Rsi == entered.Rsi && left.Rdi == entered.Rdi && left.Rbp == entered.Rbp &&
           left.R8 == entered.R8 && left.R9 == entered.R9 && left.R10 == entered.R10 && left.R11 == entered.R11 &&
           left.R12 == entered.R12 && left.R13 == entered.R13 && left.R14 == entered.R14 && left.R15 == entered.R15;
}

/* Carry and sign: arithmetic flags no gate instruction leaves set together by
 * chance; IF is what user mode has. */
enum { Flags = 0x283, GateFlags = 0x202, DirectionFlag = 0x400 };

static int check_inside(unsigned i, uint64_t rip, unsigned skew)
{
    const unsigned vector = stock_fexit_gate_vector(i);
    StockFexitCounts counts, expected;
    memset(&counts, 0, sizeof counts);
    memset(&expected, 0, sizeof expected);
    if (vector == 2u) expected.nmi = 1;
    else if (vector == 30u) expected.sx = 1;
    else if (vector == StockFexitTimerVector) expected.taken = 1;
    else if (vector == StockFexitSpuriousVector) expected.spurious = 1;
    else { expected.stray = 1; expected.vector = vector; }
    const uint64_t rsp = enter(i, rip, Flags, GateFlags, skew, &counts);
    CHECK(!halted && !reports);
    CHECK(!memcmp((const void *)&counts, (const void *)&expected, sizeof counts));
    CHECK(left.Rip == rip);
    CHECK(left.Rsp == rsp);
    CHECK((left.EFlags & 0xcd5u) == (Flags & 0xcd5u));
    CHECK(registers_kept());
    return 0;
}

enum { NmiGate = 16 };

/* An NMI whose saved RIP lies in the counting part of the gates. RAX is the
 * counters (`own`) or some other readable memory. */
static int check_nested(uint8_t *rip, int own, const uint8_t *trap)
{
    StockFexitCounts counts, expected;
    memset(&counts, 0, sizeof counts);
    if (own) counts.self = (uint64_t)&counts;
    expected = counts;
    if (own) expected.nmi = 1;
    const uint8_t kept = *rip;
    *rip = 0xcc; /* the interrupted instruction must not run here */
    const uint64_t rsp = enter(NmiGate, (uint64_t)rip, Flags, GateFlags, 8, &counts);
    *rip = kept;
    CHECK(!halted && !reports);
    CHECK(!memcmp((const void *)&counts, (const void *)&expected, sizeof counts));
    CHECK(registers_kept());
    if (own) {
        CHECK(left.Rip == (uint64_t)rip && left.Rsp == rsp);
        CHECK((left.EFlags & 0xcd5u) == (Flags & 0xcd5u));
    } else CHECK(left.Rip == (uint64_t)trap && left.Rsp == entered.Rsp); /* the frame untouched, RSP at it */
    return 0;
}

/* Where an event goes that is not the window's, on a board with several
 * vCPUs: an NMI to the next NMI gate without a line, the others behind their
 * line to the fail-stop that leaves a mark. */
static int check_next(const uint8_t *trap)
{
    const uint64_t nmi_next = StockDlNmiNext, fault_next = StockDlFaultNext;
    StockFexitCounts counts;
    memset(&counts, 0, sizeof counts);
    counts.self = (uint64_t)&counts;
    StockDlNmiNext = StockDlFaultNext = (uint64_t)trap;
    const uint64_t away[] = { (uint64_t)StockDlW0 - 1, (uint64_t)StockDlW1 + 1, (uint64_t)StockDlC0 - 1, (uint64_t)StockDlC1 + 1 };
    for (unsigned k = 0; k < sizeof away / sizeof away[0]; ++k) {
        enter(NmiGate, away[k], Flags, GateFlags, 0, &counts);
        CHECK(!halted && !reports && left.Rip == (uint64_t)trap && left.Rsp == entered.Rsp && registers_kept());
        const uint64_t *frame = (const uint64_t *)entered.Rsp;
        CHECK(frame[0] == away[k] && frame[2] == Flags && !counts.nmi);
    }
    for (unsigned i = 0; i < StockFexitGates; ++i) {
        if (i == NmiGate) continue;
        StockDlReported = 0;
        for (unsigned again = 0; again < 2; ++again) {
            enter(i, (uint64_t)StockDlW0 - 1, Flags, GateFlags, 0, &counts);
            CHECK(!halted && reports == (again ? 0u : 1u) && left.Rip == (uint64_t)trap);
        }
    }
    StockDlNmiNext = nmi_next;
    StockDlFaultNext = fault_next;
    return 0;
}

static int check_outside(unsigned i, uint64_t rip, unsigned skew)
{
    StockFexitCounts counts, none;
    memset(&counts, 0, sizeof counts);
    memset(&none, 0, sizeof none);
    StockDlReported = 0;
    enter(i, rip, Flags, GateFlags | DirectionFlag, skew, &counts);
    CHECK(halted && reports == 1);
    CHECK(report_vector == stock_fexit_gate_vector(i));
    CHECK(report_rip == rip);
    CHECK(report_window == (uint64_t)StockDlW0);
    CHECK((report_stack & 15u) == 8u); /* RSP was a multiple of 16 at the CALL */
    CHECK(!(report_flags & DirectionFlag));
    /* the callee's shadow space did not reach the frame */
    const uint64_t *frame = (const uint64_t *)(entered.Rsp + (stock_fexit_gate_vector(i) == 30u ? 8 : 0));
    CHECK(frame[0] == rip && frame[2] == Flags);
    CHECK(!memcmp((const void *)&counts, (const void *)&none, sizeof counts));
    /* a second event outside the window halts without a line */
    enter(i, rip, Flags, GateFlags, skew, &counts);
    CHECK(halted && !reports);
    return 0;
}

int main(void)
{
    AddVectoredExceptionHandler(1, on_exception);
    for (unsigned i = 0; i < StockFexitGates; ++i) for (unsigned skew = 0; skew <= 8; skew += 8) {
        if (check_inside(i, (uint64_t)StockDlW0, skew) || check_inside(i, (uint64_t)StockDlW1, skew)) return 1;
        if (check_outside(i, (uint64_t)StockDlW0 - 1, skew) || check_outside(i, (uint64_t)StockDlW1 + 1, skew)) return 1;
    }
    uint8_t *trap = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    DWORD was;
    gate_now = NmiGate;
    CHECK(trap && StockDlC1 > StockDlC0);
    trap[0] = 0xcc;
    if (check_next(trap)) return 1;
    CHECK(VirtualProtect((void *)StockDlC0, (size_t)(StockDlC1 - StockDlC0) + 1, PAGE_EXECUTE_READWRITE, &was));
    const uint64_t nmi_next = StockDlNmiNext;
    StockDlNmiNext = (uint64_t)trap;
    for (uint8_t *rip = (uint8_t *)StockDlC0; rip <= StockDlC1; ++rip)
        if (check_nested(rip, 1, trap) || check_nested(rip, 0, trap)) return 1;
    StockDlNmiNext = nmi_next;
    puts("stock forced exit gates: PASS");
    return 0;
}
