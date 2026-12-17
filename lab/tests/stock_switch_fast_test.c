/* Host test of the real entry stub's CR8 loop (firmware/stock_switch.asm).
 * Both builds of the stub are linked into this program: StockSwitch
 * (HV_WITH_EXIT_PROFILE=0) and StockSwitchProfiled (=1). The guest is a C
 * function standing in for RunGprGuest; no VMRUN is executed. The stub's
 * VMSAVE/VMLOAD fault in user mode and a vectored handler steps over them,
 * recording the opcode and its RAX operand, so the world-switch order is
 * checked too. Exit 77 means the processor's XSAVE state was not admitted
 * and nothing was run.
 *
 * What it shows: with the same scripted exits both builds leave the same
 * VMCB, GPR bank, TPR, number of guest entries and VMSAVE/VMLOAD sequence
 * as a C model of the loop; the profiled build's report counts exactly the
 * exits retired in the stub and its ticks lie outside the guest's time; a
 * pair whose second sample is lower than its first is counted as backward
 * and adds no ticks (forced by rewriting the stub's saved first sample from
 * a fault taken between the two samples).
 * What it does not show: VMRUN, #VMEXIT or anything about a real guest.
 *
 * Build and run from the repository root (x64 MSVC developer prompt):
 *   ml64 /nologo /c /Ifirmware /DHV_WITH_EXIT_PROFILE=0 /Fobuild\stock_switch_off.obj firmware\stock_switch.asm
 *   ml64 /nologo /c /Ifirmware /DHV_WITH_EXIT_PROFILE=1 /Fobuild\stock_switch_on.obj firmware\stock_switch.asm
 *   cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_switch_fast_test.c /Fobuild\stock_switch_fast_test.obj /Febuild\stock_switch_fast_test.exe /link build\stock_switch_off.obj build\stock_switch_on.obj && build\stock_switch_fast_test.exe */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_xstate.h"
#include "../../firmware/stock_exit_profile.h" /* StockSwitchFast */
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

extern void StockSwitch(UINT64 vmcb_pa, UINT64 frame[14], UINT64 ext_host_pa, StockXstatePair *banks, UINT32 *tpr_ptr);
extern void StockSwitchProfiled(UINT64 vmcb_pa, UINT64 frame[14], UINT64 ext_host_pa, StockXstatePair *banks,
                                UINT32 *tpr_ptr, StockSwitchFast *fast);

/* VMCB state-save offsets the stub uses (APM vol. 2 Appendix B). */
enum { ExitCode = 0x70, Info1 = 0x78, NextRip = 0xc8, CsAttrib = 0x412, Rip = 0x578, Rsp = 0x5d8, Rax = 0x5f8 };
#define V64(vmcb, at) (*(UINT64 *)((vmcb) + (at)))
#define V16(vmcb, at) (*(UINT16 *)((vmcb) + (at)))

static __declspec(align(4096)) UINT8 vmcb_page[4096], ext_host_page[4096];
static StockXstatePair banks;
static UINT64 frame[14];
/* The TPR cell has a page of its own so that the stub's access to it, which
 * lies between its two TSC samples, can be made to fault once. */
static UINT32 *tpr_cell;
/* The stub's frame slot for the first sample (stock_switch.asm, "Frame
 * slots"). Rewritten from the fault handler to force a backward pair. */
enum { StubBeginSampleSlot = 0x50 };
static int poison_begin_sample;
static unsigned tpr_faults;

/* GPR number -> storage, from RunGprGuest's bank order (vcpu_gpr.asm):
 * RBX RCX RDX RBP RSI RDI R8..R15; RAX and RSP live in the VMCB. */
static UINT64 *gpr_slot(UINT8 *vmcb, UINT64 *bank, unsigned gpr)
{
    static const signed char index[16] = { -1, 1, 2, 0, -1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
    return gpr == 0 ? &V64(vmcb, Rax) : gpr == 4 ? &V64(vmcb, Rsp) : &bank[index[gpr]];
}

/* The scripted guest: @cr8_exits CR8 exits, then one exit with @last_code. */
static struct { unsigned cr8_exits; UINT64 last_code, spin; int long_mode; } script;
static unsigned guest_calls;
static UINT64 guest_ticks, lcg_state, expect_rip;
static int rip_followed;

static UINT64 lcg(void)
{
    lcg_state = lcg_state * 6364136223846793005ull + 1442695040888963407ull;
    return lcg_state ^ (lcg_state >> 29);
}

/* Stands in for firmware/vcpu_gpr.asm RunGprGuest: "runs" the guest until
 * its next exit and leaves the exit in the VMCB as the processor would. */
void RunGprGuest(UINT8 *vmcb, UINT64 *bank)
{
    UINT64 begin = __rdtsc();
    volatile UINT64 spin;
    if (V64(vmcb, Rip) != expect_rip) rip_followed = 0; /* a retired exit resumes at its nRIP */
    for (spin = 0; spin < script.spin; ++spin) { }
    if (guest_calls < script.cr8_exits) {
        UINT64 pick = lcg(), value = lcg();
        unsigned gpr = (unsigned)(pick & 15);
        int write = (int)(pick >> 4) & 1;
        if (write) *gpr_slot(vmcb, bank, gpr) = value; /* the register the guest moves to CR8 */
        V64(vmcb, ExitCode) = write ? 0x18 : 0x08;
        V64(vmcb, Info1) = (1ull << 63) | gpr;
        V64(vmcb, NextRip) = V64(vmcb, Rip) + 3 + ((pick >> 5) & 1);
        expect_rip = V64(vmcb, NextRip);
    } else {
        V64(vmcb, ExitCode) = script.last_code;
        V64(vmcb, Info1) = 0x1234;
        V64(vmcb, NextRip) = V64(vmcb, Rip) + 2;
    }
    V16(vmcb, CsAttrib) = script.long_mode ? 0x29b : 0x09b; /* L bit = attrib bit 9 */
    ++guest_calls;
    guest_ticks += __rdtsc() - begin;
}

/* VMSAVE (0F 01 DB) and VMLOAD (0F 01 DA) cannot run here; step over them.
 * A fault on the protected TPR page is the other expected exception: open
 * the page, optionally plant a first sample from the far future in the
 * stub's frame, and retry the access. */
static struct { UINT8 opcode; UINT64 rax; } world[8];
static unsigned world_count;
static LONG CALLBACK skip_vmsave_vmload(EXCEPTION_POINTERS *info)
{
    const UINT8 *at = (const UINT8 *)info->ContextRecord->Rip;
    DWORD code = info->ExceptionRecord->ExceptionCode, old;
    if (code == EXCEPTION_ACCESS_VIOLATION && info->ExceptionRecord->NumberParameters >= 2 &&
        info->ExceptionRecord->ExceptionInformation[1] == (ULONG_PTR)tpr_cell) {
        if (!VirtualProtect(tpr_cell, 4096, PAGE_READWRITE, &old)) return EXCEPTION_CONTINUE_SEARCH;
        if (poison_begin_sample) *(UINT64 *)(info->ContextRecord->Rsp + StubBeginSampleSlot) = ~0ull;
        ++tpr_faults;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if ((code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_PRIV_INSTRUCTION) ||
        at[0] != 0x0f || at[1] != 0x01 || (at[2] != 0xda && at[2] != 0xdb)) return EXCEPTION_CONTINUE_SEARCH;
    if (world_count < 8) { world[world_count].opcode = at[2]; world[world_count].rax = info->ContextRecord->Rax; }
    ++world_count;
    info->ContextRecord->Rip += 3;
    return EXCEPTION_CONTINUE_EXECUTION;
}

/* The loop the stub implements, in C, with the CR8 emulation of the run
 * loop's own handler (stock_uefi.h): read = TPR[7:4] zero-extended into the
 * register, write = register[3:0] into TPR[7:4]. */
static void model_switch(UINT8 *vmcb, UINT64 *bank, UINT32 *tpr_ptr)
{
    unsigned handled = 0;
    RunGprGuest(vmcb, bank);
    while (tpr_ptr && (V64(vmcb, ExitCode) == 0x08 || V64(vmcb, ExitCode) == 0x18) && (V16(vmcb, CsAttrib) & 0x200)) {
        UINT64 *reg = gpr_slot(vmcb, bank, (unsigned)(V64(vmcb, Info1) & 15));
        if (V64(vmcb, ExitCode) == 0x08) *reg = (*tpr_ptr >> 4) & 0xf;
        else *tpr_ptr = ((UINT32)*reg & 0xf) << 4;
        if (++handled >= 1024) break; /* the 1024th stays in the VMCB for the C handler */
        V64(vmcb, Rip) = V64(vmcb, NextRip);
        RunGprGuest(vmcb, bank);
    }
}

typedef struct {
    UINT8 vmcb[4096];
    UINT64 frame[14], world_rax[4], total_ticks, guest_ticks;
    UINT32 tpr;
    unsigned guest_calls, world_count;
    UINT8 world_opcode[4];
    int rip_followed;
    StockSwitchFast fast;
    UINT64 canary[2];
    unsigned tpr_faults;
} Outcome;

enum { Model, Off, On };

/* @fault_first: the first access to the TPR cell faults; in the profiled
 * build the handler then makes that exit's pair read backwards. */
static void run(int which, int with_tpr, int fault_first, Outcome *out)
{
    struct { UINT64 before; StockSwitchFast fast; UINT64 after; } box;
    UINT64 begin;
    DWORD old;
    unsigned i;
    memset(vmcb_page, 0, sizeof vmcb_page);
    for (i = 0; i < 14; ++i) frame[i] = 0x1111111111111111ull * (i + 1);
    V64(vmcb_page, Rax) = 0xaaaaaaaaaaaaaaaaull; V64(vmcb_page, Rsp) = 0x5555555555555550ull;
    V64(vmcb_page, Rip) = 0xfffff80000001000ull;
    *tpr_cell = 0x30;
    tpr_faults = 0; poison_begin_sample = fault_first && which == On;
    if (fault_first) VirtualProtect(tpr_cell, 4096, PAGE_NOACCESS, &old);
    stock_xstate_cold(&banks);
    lcg_state = 0x9e3779b97f4a7c15ull; guest_calls = 0; guest_ticks = 0; world_count = 0; rip_followed = 1;
    expect_rip = V64(vmcb_page, Rip);
    memset(world, 0, sizeof world);
    box.before = 0x0123456789abcdefull; box.after = 0xfedcba9876543210ull;
    memset(&box.fast, 0xee, sizeof box.fast); /* the stub must zero its report */
    begin = __rdtsc();
    if (which == Model) model_switch(vmcb_page, frame, with_tpr ? tpr_cell : 0);
    else if (which == Off)
        StockSwitch((UINT64)(UINT_PTR)vmcb_page, frame, (UINT64)(UINT_PTR)ext_host_page, &banks,
                    with_tpr ? tpr_cell : 0);
    else
        StockSwitchProfiled((UINT64)(UINT_PTR)vmcb_page, frame, (UINT64)(UINT_PTR)ext_host_page, &banks,
                            with_tpr ? tpr_cell : 0, &box.fast);
    memset(out, 0, sizeof *out);
    out->total_ticks = __rdtsc() - begin;
    out->guest_ticks = guest_ticks;
    memcpy(out->vmcb, vmcb_page, sizeof out->vmcb);
    memcpy(out->frame, frame, sizeof out->frame);
    out->tpr_faults = tpr_faults; /* before this function reads the cell itself */
    out->tpr = *tpr_cell; out->guest_calls = guest_calls; out->world_count = world_count; out->rip_followed = rip_followed;
    for (i = 0; i < 4; ++i) { out->world_opcode[i] = world[i].opcode; out->world_rax[i] = world[i].rax; }
    out->fast = box.fast; out->canary[0] = box.before; out->canary[1] = box.after;
}

static int same_guest_view(const Outcome *a, const Outcome *b)
{
    return !memcmp(a->vmcb, b->vmcb, sizeof a->vmcb) && !memcmp(a->frame, b->frame, sizeof a->frame) &&
           a->tpr == b->tpr && a->guest_calls == b->guest_calls && a->rip_followed && b->rip_followed;
}

/* One script through the model and both stubs. @retired: CR8 exits the
 * stub must have retired; @entries: guest entries it must have made;
 * @backward: 1 makes the first retired exit's pair read backwards. */
static Outcome model, off, on;
static int scenario(unsigned cr8_exits, UINT64 last_code, int long_mode, int with_tpr, UINT64 spin,
                    unsigned retired, unsigned entries, unsigned backward)
{
    script.cr8_exits = cr8_exits; script.last_code = last_code; script.long_mode = long_mode; script.spin = spin;
    run(Model, with_tpr, (int)backward, &model); run(Off, with_tpr, (int)backward, &off);
    run(On, with_tpr, (int)backward, &on);
    CHECK(model.guest_calls == entries);
    CHECK(model.tpr_faults == backward && off.tpr_faults == backward && on.tpr_faults == backward);
    CHECK(same_guest_view(&model, &off));
    CHECK(same_guest_view(&model, &on));
    /* VMSAVE host, VMLOAD guest ... VMSAVE guest, VMLOAD host, in both builds */
    CHECK(off.world_count == 4 && on.world_count == 4 && !memcmp(off.world_opcode, "\xdb\xda\xdb\xda", 4));
    CHECK(!memcmp(off.world_opcode, on.world_opcode, 4) && !memcmp(off.world_rax, on.world_rax, sizeof off.world_rax));
    CHECK(off.world_rax[0] == (UINT64)(UINT_PTR)ext_host_page && off.world_rax[1] == (UINT64)(UINT_PTR)vmcb_page &&
          off.world_rax[2] == (UINT64)(UINT_PTR)vmcb_page && off.world_rax[3] == (UINT64)(UINT_PTR)ext_host_page);
    /* the report: exactly the retired exits, nothing outside the object */
    CHECK(on.fast.retired == retired && on.fast.backward == backward);
    CHECK(on.canary[0] == 0x0123456789abcdefull && on.canary[1] == 0xfedcba9876543210ull);
    CHECK(retired > backward ? on.fast.cycles >= retired - backward : on.fast.cycles == 0);
    /* every tick of the report was spent in the stub, none in the guest */
    CHECK(on.fast.cycles <= on.total_ticks - on.guest_ticks);
    return 0;
}

int main(void)
{
    if (!stock_xstate_cpu_bytes()) { puts("Admission refused; stub not run"); return 77; }
    CHECK(AddVectoredExceptionHandler(1, skip_vmsave_vmload));
    tpr_cell = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    CHECK(tpr_cell);
    /* no CR8 exit at all: one entry, empty report */
    if (scenario(0, 0x72, 1, 1, 0, 0, 1, 0)) return 1;
    CHECK(V64(on.vmcb, ExitCode) == 0x72);
    /* 300 CR8 exits, then an exit for C: all 300 retired in the stub */
    if (scenario(300, 0x7b, 1, 1, 0, 300, 301, 0)) return 1;
    CHECK(V64(on.vmcb, ExitCode) == 0x7b && V64(on.vmcb, Info1) == 0x1234);
    /* an uninterrupted run: 1023 retired, the 1024th handed to C still at its own RIP */
    if (scenario(5000, 0x72, 1, 1, 0, 1023, 1024, 0)) return 1;
    CHECK((V64(on.vmcb, ExitCode) | 0x10) == 0x18 && V64(on.vmcb, Rip) != V64(on.vmcb, NextRip));
    /* fast path off for this entry (no TPR pointer): the first CR8 exit goes to C untouched */
    if (scenario(10, 0x72, 1, 0, 0, 0, 1, 0)) return 1;
    CHECK((V64(on.vmcb, ExitCode) | 0x10) == 0x18 && on.tpr == 0x30);
    /* CR8 exit outside 64-bit code: not the stub's to emulate */
    if (scenario(10, 0x72, 0, 1, 0, 0, 1, 0)) return 1;
    CHECK((V64(on.vmcb, ExitCode) | 0x10) == 0x18 && on.tpr == 0x30);
    /* a counter that reads lower at the second sample: that exit is still
     * retired and counted, it adds no ticks, and it is reported as backward;
     * the guest sees the same as in the other two runs. A single exit, so
     * the report's ticks must be exactly zero. */
    if (scenario(1, 0x72, 1, 1, 0, 1, 2, 1)) return 1;
    CHECK(on.fast.cycles == 0);
    if (scenario(40, 0x72, 1, 1, 0, 40, 41, 1)) return 1;
    /* a slow guest: its time must not appear in the report. 201 entries of
     * 10^5 loop iterations each dwarf everything else in the call, so a
     * pair that bracketed the guest instead of the handling would break
     * the bound checked in scenario() (report <= call time - guest time). */
    if (scenario(200, 0x72, 1, 1, 100000, 200, 201, 0)) return 1;
    CHECK(on.guest_ticks > 201 * 10000ull && on.guest_ticks > 8 * (on.total_ticks - on.guest_ticks));
    puts("stock switch fast path: PASS");
    return 0;
}
