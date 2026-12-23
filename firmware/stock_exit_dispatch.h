/** @file Dispatch and completion steps of the stock BSP exit loop.
 * AMD APM vol. 2 (24593 r3.46) §15.6 (#VMEXIT), §15.7.1 (nRIP, VMCB 0C8h,
 * CPUID Fn8000_000A_EDX[NRIPS]), §15.20 (EVENTINJ, VMCB 0A8h), §8.2 and
 * Table 8-1 (exception vectors). Operates on one private, stopped guest
 * VMCB through an L1 host-virtual pointer; no privileged instruction, no
 * guest memory access, no firmware service.
 *
 * Order per exit: EXITCODE -> Table C-1 row -> "was it requested" ->
 * kind -> handler -> outcome -> completion. A step that cannot name its
 * input returns a Terminal verdict; nothing falls through to a resume.
 * EVENTINJ itself is written only by the guest event layer (stock_event.h):
 * an Inject outcome is handed to it here and reaches VMCB 0A8h in
 * stock_event_enter(). */
#ifndef HV_STOCK_EXIT_DISPATCH_H
#define HV_STOCK_EXIT_DISPATCH_H
#include "stock_gpr.h"
#include "stock_exit_table.h"
#include "stock_exit_policy.h"
#include "stock_event.h"

/** Exception vectors 0-31 (APM vol. 2 Table 8-1): mnemonic and whether the
 * processor pushes an error code (§8.2.x "Error Code Returned"). EVENTINJ
 * must carry EV exactly when the processor would push one, or the guest
 * handler's stack frame is off by it. In real mode it pushes none, whatever
 * this table says: stock_event_exception() drops the code there. */
typedef struct { const char *name; uint8_t has_error; } StockExceptionRow;
static const StockExceptionRow stock_exception_rows[32]={
    {"#DE",0},{"#DB",0},{"NMI",0},{"#BP",0},{"#OF",0},{"#BR",0},{"#UD",0},{"#NM",0},
    {"#DF",1},{"reserved 9",0},{"#TS",1},{"#NP",1},{"#SS",1},{"#GP",1},{"#PF",1},{"reserved 15",0},
    {"#MF",0},{"#AC",1},{"#MC",0},{"#XF",0},{"reserved 20",0},{"#CP",1},{"reserved 22",0},{"reserved 23",0},
    {"reserved 24",0},{"reserved 25",0},{"reserved 26",0},{"reserved 27",0},{"#HV",0},{"#VC",1},{"#SX",1},{"reserved 31",0}
};

/** Whether the stopped guest runs 64-bit code (EFER.LMA and CS.L). Elsewhere
 * its instruction pointer has 32 bits (AMD APM vol. 1, 24592 Rev. 3.25,
 * physical p. 61). */
static inline int stock_exit_code64(UINT8 *vmcb)
{
    return (FIELD(UINT64,GuestEfer)&0x400) && (FIELD(UINT16,Cs+2)&0x200);
}
/** Length of the intercepted instruction by nRIP, counted in the width of the
 * instruction pointer: 2 for a CPUID at FFFFFFFEh in 32-bit code, whether the
 * processor saved nRIP as 0 or as 1_0000_0000h. Any other nRIP than the end of
 * an instruction at RIP gives 0 or more than 15. */
static inline UINT64 stock_exit_insn_bytes(UINT8 *vmcb)
{
    const UINT64 bytes=FIELD(UINT64,NextRip)-FIELD(UINT64,Rip);
    return stock_exit_code64(vmcb) ? bytes : (UINT32)bytes;
}

/** Retire the intercepted instruction: complete it with nRIP (VMCB 0C8h) as
 * the next RIP (stock_event_insn_done, which ends the interrupt shadow and
 * queues the single-step trap in `events`).
 * `svm_features` is CPUID Fn8000_000A_EDX of the BSP. Without NRIPS (bit 3)
 * nothing is decoded or guessed: the run stops ("NRIPS ABSENT"); admission
 * already refuses such a CPU. nRIP must be 1..15 bytes past RIP, the range
 * of one x86 instruction; anything else stops ("NRIP OUT OF RANGE") with
 * nothing changed. Returns NULL on success. Call once, after the
 * instruction's effects succeeded. IOIO does not use this: its next rIP is
 * EXITINFO2.
 * The next RIP may be non-canonical or past the CS limit, behind the last
 * instruction of the address space or of the segment. That instruction has
 * completed; the #GP(0) belongs to the next fetch (AMD APM vol. 2, 24593
 * Rev. 3.46, Table 8-6, physical p. 720), and VMRUN delivers it in the guest
 * for such an rIP (§15.5.1, physical p. 987). */
static inline const char *stock_exit_retire(UINT8 *vmcb, UINT32 svm_features, StockEvents *events)
{
    if (!(svm_features&(1u<<3))) return "NRIPS ABSENT";
    const UINT64 bytes=stock_exit_insn_bytes(vmcb), next=FIELD(UINT64,NextRip);
    if (!bytes || bytes>15) return "NRIP OUT OF RANGE";
    return stock_event_insn_done(events,vmcb,stock_exit_code64(vmcb) ? next : (UINT32)next);
}

/** Queue one hardware exception (EVENTINJ type 3) for the next VMRUN at the
 * current guest RIP (#BP and #OF: at the exit's nRIP, the return address
 * the trap pushes), and drop that vector's intercept for that one entry
 * (`*inject_vec`) exactly as the proven re-injection path does. The
 * exception is handed to the guest event layer, the only writer of
 * EVENTINJ: stock_event_enter() puts it into VMCB 0A8h before the VMRUN.
 * `events` and `apic` are the vCPU's event state and board xAPIC.
 * `inject_vec` is the same vCPU's record of the dropped intercept
 * (StockVcpu.inject_vec): it receives the vector on success and is not
 * written on a refusal.
 * Refuses, changing nothing, when: the vector is not 0-31 or is 2 (NMI is
 * not an exception: VMRUN would fail with VMEXIT_INVALID, §15.20);
 * `has_error` disagrees with the vector's definition; EVENTINJ.V is still
 * set (stock_event_exited() has not consumed the last entry's event); or an
 * event is already queued and this exception is not the one the exit
 * intercepted.
 * Only an intercepted exception (EXITCODE 40h + vector) may meet a queued
 * event, namely the delivery it interrupted (EXITINTINFO, §15.7.2). The
 * event layer then combines the two by the x86 rule (stock_event_exception:
 * #DF, or the new exception with the first one put back) and can return its
 * own stop, "GUEST TRIPLE FAULT" among them; after any stop the guest is
 * never entered again. Returns NULL on success, else the static stop
 * reason. */
static inline const char *stock_exit_inject(UINT8 *vmcb, unsigned vector, int has_error, UINT32 error,
                                            StockEvents *events, StockXapic *apic, unsigned *inject_vec)
{
    if (vector>=32 || vector==2) return "INJECT VECTOR";
    if ((has_error!=0)!=(stock_exception_rows[vector].has_error!=0)) return "INJECT ERROR CODE";
    if ((FIELD(UINT32,0xa8)&(1u<<31)) || (events->queued && FIELD(UINT64,ExitCode)!=0x40u+vector))
        return "EVENT ALREADY QUEUED";
    const char *stop=stock_event_exception(events,vmcb,apic,vector,error);
    if (stop) return stop;
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2 & ~(1u<<vector);
    *inject_vec=vector;
    return 0;
}

/** Apply a handler verdict to the VMCB. Returns NULL when the guest may be
 * entered again, else the static stop reason. Resume changes nothing here;
 * Advance retires through nRIP; Inject queues the exception in `events`
 * (stock_exit_inject) and records the dropped intercept in `*inject_vec`;
 * Terminal (or any value outside the enum) stops. A Terminal verdict
 * without a reason is itself a named stop. `vmcb`, `events`, `apic` and
 * `inject_vec` belong to one vCPU. */
static inline const char *stock_exit_complete(UINT8 *vmcb, UINT32 svm_features, StockExitResult result,
                                              StockEvents *events, StockXapic *apic, unsigned *inject_vec)
{
    switch (result.outcome) {
    case StockOutcomeResume: return 0;
    case StockOutcomeAdvance: return stock_exit_retire(vmcb,svm_features,events);
    case StockOutcomeInject: return stock_exit_inject(vmcb,result.vector,result.has_error,result.error,events,apic,inject_vec);
    case StockOutcomeTerminal: return result.reason ? result.reason : "TERMINAL WITHOUT REASON";
    default: return "UNKNOWN OUTCOME";
    }
}

/** Handler of one exit kind. `context` is the loop's private state; `vmcb`
 * and `frame` are the stopped guest (VMCB page base, RunGprGuest bank). A
 * handler that refuses its input returns Terminal without changing guest
 * state. Effects are never rolled back: a handler that already applied
 * them and then cannot finish (HLT without a wake source), or whose
 * completion step fails (nRIP out of range after an Advance, an event
 * already queued at an Inject), ends in a Terminal stop and the guest is
 * never entered again. */
typedef StockExitResult (*StockExitHandler)(void *context, UINT8 *vmcb, UINT64 frame[14]);

/** Log throttle for markers of resumable outcomes (an injected #GP or #UD,
 * a CPUID leaf answered with zero).
 * One slot per distinct marker name (compared by address: each name is one
 * string literal). Zero-initialise once per run. */
enum { StockMarkSlots=16 }; /* not fewer than the resumable marker names: one without a slot is not throttled */
typedef struct { const char *marker[StockMarkSlots]; UINT64 count[StockMarkSlots]; } StockMarkLog;

/** Count one occurrence of `marker` and say whether to log it: the first
 * 16 occurrences of each marker, then every occurrence whose ordinal is a
 * power of two, so no marker is ever silent from its first use and a guest
 * loop cannot flood the serial log. A marker that finds no free slot is
 * always logged. Terminal markers do not go through this: they always log. */
static inline int stock_exit_mark_due(StockMarkLog *log, const char *marker)
{
    for (unsigned i=0;i<StockMarkSlots;++i) {
        if (!log->marker[i]) log->marker[i]=marker;
        if (log->marker[i]!=marker) continue;
        const UINT64 seen=log->count[i]++;
        return seen<16 || !((seen+1)&seen);
    }
    return 1;
}

/** Route the exit in VMCB 070h to its handler.
 * `handlers` has one entry per StockExitKind; `vectors` is the admitted
 * intercept policy (stock_policy_vectors). Containment, each with its own
 * marker and no call into a handler:
 *   - EXITCODE with no Table C-1 row           -> "UNLISTED EXITCODE"
 *   - listed code whose intercept L1 never set -> "EXIT NOT IN INTERCEPT POLICY"
 *   - kind with no handler                     -> "EXIT KIND WITHOUT OWNER" */
static inline StockExitResult stock_exit_dispatch(const StockExitHandler handlers[StockExitKindCount],
        const UINT32 vectors[6], void *context, UINT8 *vmcb, UINT64 frame[14])
{
    UINT64 code=FIELD(UINT64,ExitCode);
    const StockExitRow *row=stock_exit_find(code);
    if (!row) return stock_exit_terminal("UNLISTED EXITCODE","UNH:UNLISTED");
    if (!stock_policy_requested(code,vectors)) return stock_exit_terminal("EXIT NOT IN INTERCEPT POLICY","UNH:UNREQUESTED");
    StockExitHandler handler=handlers[row->kind];
    if (!handler) return stock_exit_terminal("EXIT KIND WITHOUT OWNER","UNH:UNOWNED");
    return handler(context,vmcb,frame);
}

/** True when every kind except the lookup miss has a handler. Checked once
 * before the first entry so a forgotten kind refuses the launch instead of
 * waiting for the guest to find it. */
static inline int stock_exit_handlers_complete(const StockExitHandler handlers[StockExitKindCount])
{
    for (unsigned kind=StockExitUnlisted+1;kind<StockExitKindCount;++kind) if (!handlers[kind]) return 0;
    return 1;
}
#endif
