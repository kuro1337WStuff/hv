/* Host-only: EXITCODE table against a literal transcription of AMD APM
 * vol. 2 (24593 r3.46) Appendix C Table C-1, pages 801-803.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_exit_table_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_exit_table.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

/* Table C-1 as printed: code (or inclusive range), mnemonic. Kept separate
 * from the firmware table on purpose; a row missing there fails here. */
typedef struct { uint64_t first, last; const char *name; int kind; } Manual;
#define NEG(n) (~UINT64_C(0)-((n)-1))
static const Manual manual[]={
    {0x00,0x0f,"VMEXIT_CR[0-15]_READ",StockExitCrAccess},
    {0x10,0x1f,"VMEXIT_CR[0-15]_WRITE",StockExitCrAccess},
    {0x20,0x2f,"VMEXIT_DR[0-15]_READ",StockExitDrAccess},
    {0x30,0x3f,"VMEXIT_DR[0-15]_WRITE",StockExitDrAccess},
    {0x40,0x5f,"VMEXIT_EXCP[0-31]",StockExitException},
    {0x60,0x60,"VMEXIT_INTR",StockExitIntr},
    {0x61,0x61,"VMEXIT_NMI",StockExitNmi},
    {0x62,0x62,"VMEXIT_SMI",StockExitSmi},
    {0x63,0x63,"VMEXIT_INIT",StockExitInit},
    {0x64,0x64,"VMEXIT_VINTR",StockExitVintr},
    {0x65,0x65,"VMEXIT_CR0_SEL_WRITE",StockExitCrAccess},
    {0x66,0x66,"VMEXIT_IDTR_READ",StockExitDescriptor},
    {0x67,0x67,"VMEXIT_GDTR_READ",StockExitDescriptor},
    {0x68,0x68,"VMEXIT_LDTR_READ",StockExitDescriptor},
    {0x69,0x69,"VMEXIT_TR_READ",StockExitDescriptor},
    {0x6a,0x6a,"VMEXIT_IDTR_WRITE",StockExitDescriptor},
    {0x6b,0x6b,"VMEXIT_GDTR_WRITE",StockExitDescriptor},
    {0x6c,0x6c,"VMEXIT_LDTR_WRITE",StockExitDescriptor},
    {0x6d,0x6d,"VMEXIT_TR_WRITE",StockExitDescriptor},
    {0x6e,0x6e,"VMEXIT_RDTSC",StockExitRdtsc},
    {0x6f,0x6f,"VMEXIT_RDPMC",StockExitRdpmc},
    {0x70,0x70,"VMEXIT_PUSHF",StockExitOther},
    {0x71,0x71,"VMEXIT_POPF",StockExitOther},
    {0x72,0x72,"VMEXIT_CPUID",StockExitCpuid},
    {0x73,0x73,"VMEXIT_RSM",StockExitRsm},
    {0x74,0x74,"VMEXIT_IRET",StockExitNmiWindow},
    {0x75,0x75,"VMEXIT_SWINT",StockExitOther},
    {0x76,0x76,"VMEXIT_INVD",StockExitOther},
    {0x77,0x77,"VMEXIT_PAUSE",StockExitPause},
    {0x78,0x78,"VMEXIT_HLT",StockExitHlt},
    {0x79,0x79,"VMEXIT_INVLPG",StockExitInvlpg},
    {0x7a,0x7a,"VMEXIT_INVLPGA",StockExitSvmInsn},
    {0x7b,0x7b,"VMEXIT_IOIO",StockExitIoio},
    {0x7c,0x7c,"VMEXIT_MSR",StockExitMsr},
    {0x7d,0x7d,"VMEXIT_TASK_SWITCH",StockExitOther},
    {0x7e,0x7e,"VMEXIT_FERR_FREEZE",StockExitFerrFreeze},
    {0x7f,0x7f,"VMEXIT_SHUTDOWN",StockExitShutdown},
    {0x80,0x80,"VMEXIT_VMRUN",StockExitSvmInsn},
    {0x81,0x81,"VMEXIT_VMMCALL",StockExitVmmcall},
    {0x82,0x82,"VMEXIT_VMLOAD",StockExitSvmInsn},
    {0x83,0x83,"VMEXIT_VMSAVE",StockExitSvmInsn},
    {0x84,0x84,"VMEXIT_STGI",StockExitSvmInsn},
    {0x85,0x85,"VMEXIT_CLGI",StockExitSvmInsn},
    {0x86,0x86,"VMEXIT_SKINIT",StockExitSvmInsn},
    {0x87,0x87,"VMEXIT_RDTSCP",StockExitRdtscp},
    {0x88,0x88,"VMEXIT_ICEBP",StockExitOther},
    {0x89,0x89,"VMEXIT_WBINVD",StockExitWbinvd},
    {0x8a,0x8a,"VMEXIT_MONITOR",StockExitMonitor},
    {0x8b,0x8b,"VMEXIT_MWAIT",StockExitMwait},
    {0x8c,0x8c,"VMEXIT_MWAIT_CONDITIONAL",StockExitMwait},
    {0x8e,0x8e,"VMEXIT_RDPRU",StockExitRdpru},      /* printed before 8Dh in the manual */
    {0x8d,0x8d,"VMEXIT_XSETBV",StockExitXsetbv},
    {0x8f,0x8f,"VMEXIT_EFER_WRITE_TRAP",StockExitOther},
    {0x90,0x90,"VMEXIT_CR0_WRITE_TRAP",StockExitCrAccess},
    {0x93,0x93,"VMEXIT_CR3_WRITE_TRAP",StockExitCrAccess},
    {0x94,0x94,"VMEXIT_CR4_WRITE_TRAP",StockExitCrAccess},
    {0xa0,0xa0,"VMEXIT_INVLPGB",StockExitTlbInsn},
    {0xa1,0xa1,"VMEXIT_INVLPGB_ILLEGAL",StockExitOther},
    {0xa2,0xa2,"VMEXIT_INVPCID",StockExitTlbInsn},
    {0xa3,0xa3,"VMEXIT_MCOMMIT",StockExitOther},
    {0xa4,0xa4,"VMEXIT_TLBSYNC",StockExitTlbInsn},
    {0xa5,0xa5,"VMEXIT_BUSLOCK",StockExitOther},
    {0xa6,0xa6,"VMEXIT_IDLE_HLT",StockExitOther},
    {0x400,0x400,"VMEXIT_NPF",StockExitNpf},
    {0x401,0x401,"AVIC_INCOMPLETE_IPI",StockExitOther},
    {0x402,0x402,"AVIC_NOACCEL",StockExitOther},
    {0x403,0x403,"VMEXIT_VMGEXIT",StockExitOther},
    {0x407,0x407,"VMEXIT_PML_FULL",StockExitOther},
    {0xf0000000ull,0xf0000000ull,"Unused (reserved for host)",StockExitOther},
    {NEG(1),NEG(1),"VMEXIT_INVALID",StockExitInvalid},
    {NEG(2),NEG(2),"VMEXIT_BUSY",StockExitOther},
    {NEG(3),NEG(3),"VMEXIT_IDLE_REQUIRED",StockExitOther},
    {NEG(4),NEG(4),"VMEXIT_INVALID_PMC",StockExitOther},
    {NEG(5),NEG(5),"VMEXIT_ILLSIB",StockExitOther},
    {NEG(6),NEG(6),"VMEXIT_ESMTP_TIMEOUT",StockExitOther}
};
enum { ManualCount=sizeof(manual)/sizeof(manual[0]) };

static int in_manual(uint64_t code)
{
    for (unsigned i=0;i<ManualCount;++i) if (code>=manual[i].first && code<=manual[i].last) return 1;
    return 0;
}
/* Rows whose range contains the code, by exhaustive scan (not the search). */
static unsigned owners(uint64_t code)
{
    unsigned n=0;
    for (unsigned i=0;i<StockExitRowCount;++i)
        if (code>=stock_exit_rows[i].first && code<=stock_exit_rows[i].last) ++n;
    return n;
}

int main(void)
{
    /* Shape: ascending, disjoint, named, with a real kind. */
    for (unsigned i=0;i<StockExitRowCount;++i) {
        const StockExitRow *r=&stock_exit_rows[i];
        CHECK(r->first<=r->last && r->name && r->name[0]);
        CHECK(r->kind>StockExitUnlisted && r->kind<StockExitKindCount);
        if (i) CHECK(stock_exit_rows[i-1].last<r->first);
    }
    /* Every manual code: exactly one row, the expected kind, found by the search. */
    uint64_t manual_codes=0, table_codes=0;
    for (unsigned i=0;i<ManualCount;++i) {
        for (uint64_t c=manual[i].first;;++c) {
            const StockExitRow *r=stock_exit_find(c);
            if (owners(c)!=1 || !r || (int)stock_exit_kind(c)!=manual[i].kind) {
                fprintf(stderr,"code %llx (%s): owners=%u kind=%d want %d\n",(unsigned long long)c,
                        manual[i].name,owners(c),(int)stock_exit_kind(c),manual[i].kind);
                return 1;
            }
            ++manual_codes;
            if (c==manual[i].last) break;
        }
    }
    CHECK(manual_codes==96+49+2+7+5+1+6); /* 00h-5Fh, 60h-90h, 93h/94h, A0h-A6h, 400h-403h+407h, F000_0000h, -1..-6 */
    /* The table claims nothing beyond the manual. */
    for (unsigned i=0;i<StockExitRowCount;++i) table_codes+=stock_exit_rows[i].last-stock_exit_rows[i].first+1;
    CHECK(table_codes==manual_codes);
    /* Single-code rows carry the manual's mnemonic verbatim. */
    for (unsigned i=0;i<ManualCount;++i)
        if (manual[i].first==manual[i].last && manual[i].first!=0xf0000000ull)
            CHECK(!strcmp(stock_exit_find(manual[i].first)->name,manual[i].name));

    /* Negative: every code the manual does not define is a lookup miss. */
    for (uint64_t c=0;c<0x1000;++c)
        if (!in_manual(c)) CHECK(!stock_exit_find(c) && stock_exit_kind(c)==StockExitUnlisted && !owners(c));
    static const uint64_t unlisted[]={0x91,0x92,0x95,0x9f,0xa7,0xbf,0xc0,0x3ff,0x404,0x405,0x406,0x408,
        0xefffffffull,0xf0000001ull,0x100000072ull,0x8000000000000072ull,NEG(7),NEG(0x100)};
    for (unsigned i=0;i<sizeof(unlisted)/sizeof(unlisted[0]);++i)
        CHECK(stock_exit_kind(unlisted[i])==StockExitUnlisted && !in_manual(unlisted[i]));
    /* A 32-bit view of -1 is not VMEXIT_INVALID: EXITCODE is 64 bits wide. */
    CHECK(stock_exit_kind(0xffffffffull)==StockExitUnlisted && stock_exit_kind(~UINT64_C(0))==StockExitInvalid);

    /* Result constructors: the vocabulary the loop consumes. */
    StockExitResult r=stock_exit_inject_gp0("M");
    CHECK(r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && r.error==0 && !strcmp(r.marker,"M"));
    r=stock_exit_inject_ud("U"); CHECK(r.outcome==StockOutcomeInject && r.vector==6 && !r.has_error);
    r=stock_exit_terminal("R","K"); CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"R"));
    CHECK(stock_exit_resume().outcome==StockOutcomeResume && stock_exit_advance().outcome==StockOutcomeAdvance);
    puts("stock exit table: PASS (Appendix C: every code one kind; unlisted codes miss)");
    return 0;
}
