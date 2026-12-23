/** @file EXITCODE -> exit kind -> outcome vocabulary of the stock BSP loop.
 * AMD APM vol. 2 (24593 r3.46) Appendix C Table C-1, §15.6, §15.7.1.
 * Pure data and lookups: no VMCB access, no privileged instruction, no
 * firmware service. Usable from host tests with <stdint.h> alone.
 *
 * Every row of Table C-1 appears exactly once in stock_exit_rows. An
 * EXITCODE with no row is StockExitUnlisted, which the dispatcher treats as
 * a named containment stop: it is never resumed, retired or defaulted. */
#ifndef HV_STOCK_EXIT_TABLE_H
#define HV_STOCK_EXIT_TABLE_H
#include <stdint.h>

/** Neutral exit kinds. One handler owns each kind (stock_exit_dispatch.h).
 * StockExitUnlisted is not a kind of Table C-1: it is the lookup miss. */
typedef enum {
    StockExitUnlisted,
    StockExitCrAccess,    /* 00h-1Fh MOV CR, 65h CR0 selective write, 90h/93h/94h write traps */
    StockExitDrAccess,    /* 20h-3Fh MOV DR */
    StockExitException,   /* 40h-5Fh, vector = EXITCODE - 40h */
    StockExitIntr,        /* 60h physical INTR: stays pending for the host */
    StockExitNmi,         /* 61h physical NMI */
    StockExitSmi,         /* 62h physical SMI */
    StockExitInit,        /* 63h physical INIT */
    StockExitVintr,       /* 64h virtual interrupt window */
    StockExitDescriptor,  /* 66h-6Dh IDTR/GDTR/LDTR/TR read and write */
    StockExitRdtsc,       /* 6Eh */
    StockExitCpuid,       /* 72h */
    StockExitNmiWindow,   /* 74h IRET */
    StockExitPause,       /* 77h */
    StockExitHlt,         /* 78h */
    StockExitInvlpg,      /* 79h */
    StockExitIoio,        /* 7Bh */
    StockExitMsr,         /* 7Ch, EXITINFO1 0 = RDMSR, 1 = WRMSR */
    StockExitFerrFreeze,  /* 7Eh */
    StockExitShutdown,    /* 7Fh */
    StockExitSvmInsn,     /* 7Ah INVLPGA, 80h VMRUN, 82h-86h VMLOAD VMSAVE STGI CLGI SKINIT */
    StockExitVmmcall,     /* 81h */
    StockExitRdtscp,      /* 87h */
    StockExitWbinvd,      /* 89h */
    StockExitMonitor,     /* 8Ah */
    StockExitMwait,       /* 8Bh, 8Ch */
    StockExitXsetbv,      /* 8Dh */
    StockExitRsm,         /* 73h */
    StockExitRdpru,       /* 8Eh */
    StockExitRdpmc,       /* 6Fh */
    StockExitTlbInsn,     /* A0h INVLPGB, A2h INVPCID, A4h TLBSYNC */
    StockExitNpf,         /* 400h */
    StockExitInvalid,     /* -1 VMEXIT_INVALID: L1's own VMCB was refused */
    StockExitOther,       /* every other Table C-1 row: a named refusal */
    StockExitKindCount
} StockExitKind;

/** What the loop does after a handler returns.
 * Resume:   enter the guest again; the handler changed RIP itself or not at all.
 * Advance:  retire the intercepted instruction (RIP <- nRIP), then enter.
 * Inject:   queue one exception for EVENTINJ at the unchanged RIP (#BP/#OF: at nRIP), then enter.
 * Terminal: stop the run; `reason` names the stop. Never followed by an entry. */
typedef enum {
    StockOutcomeResume, StockOutcomeAdvance, StockOutcomeInject, StockOutcomeTerminal
} StockExitOutcome;

/** Handler verdict. `reason` is a static string, required for Terminal.
 * `marker` is an optional static name the loop logs as `HV:<marker>`.
 * Out-of-contract refusals keep their terminal markers; injected-fault
 * markers depend on CPU diagnostics. vector/has_error/error describe the Inject exception
 * (APM vol. 2 §15.20; error is the pushed error code, 0 when unused). */
typedef struct {
    StockExitOutcome outcome;
    const char *reason;
    const char *marker;
    uint8_t vector, has_error;
    uint32_t error;
} StockExitResult;

static inline StockExitResult stock_exit_resume(void)
{
    StockExitResult r={StockOutcomeResume,0,0,0,0,0}; return r;
}
static inline StockExitResult stock_exit_advance(void)
{
    StockExitResult r={StockOutcomeAdvance,0,0,0,0,0}; return r;
}
static inline StockExitResult stock_exit_terminal(const char *reason, const char *marker)
{
    StockExitResult r={StockOutcomeTerminal,reason,marker,0,0,0}; return r;
}
/** #UD (vector 6) has no error code; #GP (vector 13) pushes one. */
static inline StockExitResult stock_exit_inject_ud(const char *marker)
{
    StockExitResult r={StockOutcomeInject,0,marker,6,0,0}; return r;
}
static inline StockExitResult stock_exit_inject_gp0(const char *marker)
{
    StockExitResult r={StockOutcomeInject,0,marker,13,1,0}; return r;
}

/** One row of Table C-1: inclusive EXITCODE range, owning kind and the
 * manual's mnemonic. Codes are the 64-bit VMCB 070h value; the negative
 * codes are two's complement. */
typedef struct {
    uint64_t first, last;
    uint8_t kind;
    const char *name;
} StockExitRow;

/* Ascending and disjoint: stock_exit_find binary-searches it. Gaps are real:
 * Table C-1 defines no 91h, 92h, 95h-9Fh, A7h-3FFh, 404h-406h or 408h+. */
static const StockExitRow stock_exit_rows[]={
    {0x00,0x0f,StockExitCrAccess,"VMEXIT_CR_READ"},
    {0x10,0x1f,StockExitCrAccess,"VMEXIT_CR_WRITE"},
    {0x20,0x2f,StockExitDrAccess,"VMEXIT_DR_READ"},
    {0x30,0x3f,StockExitDrAccess,"VMEXIT_DR_WRITE"},
    {0x40,0x5f,StockExitException,"VMEXIT_EXCP"},
    {0x60,0x60,StockExitIntr,"VMEXIT_INTR"},
    {0x61,0x61,StockExitNmi,"VMEXIT_NMI"},
    {0x62,0x62,StockExitSmi,"VMEXIT_SMI"},
    {0x63,0x63,StockExitInit,"VMEXIT_INIT"},
    {0x64,0x64,StockExitVintr,"VMEXIT_VINTR"},
    {0x65,0x65,StockExitCrAccess,"VMEXIT_CR0_SEL_WRITE"},
    {0x66,0x66,StockExitDescriptor,"VMEXIT_IDTR_READ"},
    {0x67,0x67,StockExitDescriptor,"VMEXIT_GDTR_READ"},
    {0x68,0x68,StockExitDescriptor,"VMEXIT_LDTR_READ"},
    {0x69,0x69,StockExitDescriptor,"VMEXIT_TR_READ"},
    {0x6a,0x6a,StockExitDescriptor,"VMEXIT_IDTR_WRITE"},
    {0x6b,0x6b,StockExitDescriptor,"VMEXIT_GDTR_WRITE"},
    {0x6c,0x6c,StockExitDescriptor,"VMEXIT_LDTR_WRITE"},
    {0x6d,0x6d,StockExitDescriptor,"VMEXIT_TR_WRITE"},
    {0x6e,0x6e,StockExitRdtsc,"VMEXIT_RDTSC"},
    {0x6f,0x6f,StockExitRdpmc,"VMEXIT_RDPMC"},
    {0x70,0x70,StockExitOther,"VMEXIT_PUSHF"},
    {0x71,0x71,StockExitOther,"VMEXIT_POPF"},
    {0x72,0x72,StockExitCpuid,"VMEXIT_CPUID"},
    {0x73,0x73,StockExitRsm,"VMEXIT_RSM"},
    {0x74,0x74,StockExitNmiWindow,"VMEXIT_IRET"},
    {0x75,0x75,StockExitOther,"VMEXIT_SWINT"},
    {0x76,0x76,StockExitOther,"VMEXIT_INVD"},
    {0x77,0x77,StockExitPause,"VMEXIT_PAUSE"},
    {0x78,0x78,StockExitHlt,"VMEXIT_HLT"},
    {0x79,0x79,StockExitInvlpg,"VMEXIT_INVLPG"},
    {0x7a,0x7a,StockExitSvmInsn,"VMEXIT_INVLPGA"},
    {0x7b,0x7b,StockExitIoio,"VMEXIT_IOIO"},
    {0x7c,0x7c,StockExitMsr,"VMEXIT_MSR"},
    {0x7d,0x7d,StockExitOther,"VMEXIT_TASK_SWITCH"},
    {0x7e,0x7e,StockExitFerrFreeze,"VMEXIT_FERR_FREEZE"},
    {0x7f,0x7f,StockExitShutdown,"VMEXIT_SHUTDOWN"},
    {0x80,0x80,StockExitSvmInsn,"VMEXIT_VMRUN"},
    {0x81,0x81,StockExitVmmcall,"VMEXIT_VMMCALL"},
    {0x82,0x82,StockExitSvmInsn,"VMEXIT_VMLOAD"},
    {0x83,0x83,StockExitSvmInsn,"VMEXIT_VMSAVE"},
    {0x84,0x84,StockExitSvmInsn,"VMEXIT_STGI"},
    {0x85,0x85,StockExitSvmInsn,"VMEXIT_CLGI"},
    {0x86,0x86,StockExitSvmInsn,"VMEXIT_SKINIT"},
    {0x87,0x87,StockExitRdtscp,"VMEXIT_RDTSCP"},
    {0x88,0x88,StockExitOther,"VMEXIT_ICEBP"},
    {0x89,0x89,StockExitWbinvd,"VMEXIT_WBINVD"},
    {0x8a,0x8a,StockExitMonitor,"VMEXIT_MONITOR"},
    {0x8b,0x8b,StockExitMwait,"VMEXIT_MWAIT"},
    {0x8c,0x8c,StockExitMwait,"VMEXIT_MWAIT_CONDITIONAL"},
    {0x8d,0x8d,StockExitXsetbv,"VMEXIT_XSETBV"},
    {0x8e,0x8e,StockExitRdpru,"VMEXIT_RDPRU"},
    {0x8f,0x8f,StockExitOther,"VMEXIT_EFER_WRITE_TRAP"},
    {0x90,0x90,StockExitCrAccess,"VMEXIT_CR0_WRITE_TRAP"},
    {0x93,0x93,StockExitCrAccess,"VMEXIT_CR3_WRITE_TRAP"},
    {0x94,0x94,StockExitCrAccess,"VMEXIT_CR4_WRITE_TRAP"},
    {0xa0,0xa0,StockExitTlbInsn,"VMEXIT_INVLPGB"},
    {0xa1,0xa1,StockExitOther,"VMEXIT_INVLPGB_ILLEGAL"},
    {0xa2,0xa2,StockExitTlbInsn,"VMEXIT_INVPCID"},
    {0xa3,0xa3,StockExitOther,"VMEXIT_MCOMMIT"},
    {0xa4,0xa4,StockExitTlbInsn,"VMEXIT_TLBSYNC"},
    {0xa5,0xa5,StockExitOther,"VMEXIT_BUSLOCK"},
    {0xa6,0xa6,StockExitOther,"VMEXIT_IDLE_HLT"},
    {0x400,0x400,StockExitNpf,"VMEXIT_NPF"},
    {0x401,0x401,StockExitOther,"AVIC_INCOMPLETE_IPI"},
    {0x402,0x402,StockExitOther,"AVIC_NOACCEL"},
    {0x403,0x403,StockExitOther,"VMEXIT_VMGEXIT"},
    {0x407,0x407,StockExitOther,"VMEXIT_PML_FULL"},
    {0xf0000000ull,0xf0000000ull,StockExitOther,"HOST_RESERVED"}, /* "Unused: reserved for host" */
    {~UINT64_C(5),~UINT64_C(5),StockExitOther,"VMEXIT_ESMTP_TIMEOUT"},  /* -6 */
    {~UINT64_C(4),~UINT64_C(4),StockExitOther,"VMEXIT_ILLSIB"},         /* -5 */
    {~UINT64_C(3),~UINT64_C(3),StockExitOther,"VMEXIT_INVALID_PMC"},    /* -4 */
    {~UINT64_C(2),~UINT64_C(2),StockExitOther,"VMEXIT_IDLE_REQUIRED"},  /* -3 */
    {~UINT64_C(1),~UINT64_C(1),StockExitOther,"VMEXIT_BUSY"},           /* -2 */
    {~UINT64_C(0),~UINT64_C(0),StockExitInvalid,"VMEXIT_INVALID"}       /* -1 */
};
enum { StockExitRowCount=sizeof(stock_exit_rows)/sizeof(stock_exit_rows[0]) };

/** Row that contains `code`, or NULL when Table C-1 defines no such
 * EXITCODE. Input is the raw VMCB 070h value; no side effects. */
static inline const StockExitRow *stock_exit_find(uint64_t code)
{
    unsigned lo=0, hi=StockExitRowCount;
    while (lo<hi) {
        unsigned mid=lo+(hi-lo)/2;
        if (code<stock_exit_rows[mid].first) hi=mid;
        else if (code>stock_exit_rows[mid].last) lo=mid+1;
        else return &stock_exit_rows[mid];
    }
    return 0;
}

/** Kind of `code`; StockExitUnlisted when Table C-1 has no row for it. */
static inline StockExitKind stock_exit_kind(uint64_t code)
{
    const StockExitRow *row=stock_exit_find(code);
    return row ? (StockExitKind)row->kind : StockExitUnlisted;
}
#endif
