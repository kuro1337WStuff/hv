/* hvwire.c - user-mode client for the diagnostic wire v5 (contract:
 * firmware\stock_hypercall.h). Establishes a DIAG session, issues one diag
 * operation, retires the session, and reports whether a hypervisor answered.
 * Usage: hvwire.exe [--vmmcall] [log-path]
 *   --vmmcall  carry the requests by VMMCALL instead of CPUID, for a hypervisor
 *              that CPUID does not reach. Without a hypervisor VMMCALL raises
 *              #UD (hvwire.asm), which is reported as NOHV. Only the answer
 *              R10 = ACCEPTED counts, so a VMM that consumes the instruction
 *              and changes RAX is NOHV as well.
 * Exit code: 0 PASS, 1 FAIL (also a bad argument), 2 NOHV. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define HV_WIRE_SENTINEL     0x4856523353454e54ull
#define HV_WIRE_ACCEPTED     0x4856523341435054ull
#define HV_WIRE_ACK          0x32535348ull
#define HV_WIRE_VERSION      5ull
#define HV_WIRE_SLOT_SESSION 12u
#define HV_WIRE_SLOT_DIAG    32u
#define HV_WIRE_CLASS_DIAG   0x10u
#define HVWIRE_TAG           0x48565754ull /* "HVWT" */

UINT64 hv_wire(UINT64 rcx_packed, UINT64 rdx_class, UINT64 r8_version,
               UINT64 r11_tag, UINT64 *out_r10, UINT64 by_vmmcall);

/* Identical to stock_wire_pack. */
static UINT64 wire_pack(unsigned slot, UINT32 seq, UINT64 data)
{
    UINT64 v = (UINT64)(slot & 0x3fu) << 58;
    v |= (UINT64)((seq >> 11) & 0x7ffu) << 47;
    v |= (UINT64)(seq & 0x7ffu) << 36;
    v |= data & ((1ull << 36) - 1ull);
    return v;
}

enum { ST_ACCEPTED, ST_REJECTED, ST_NOHV };

static FILE *g_log;
static int g_by_vmmcall;

static void emit(const char *line)
{
    fputs(line, stdout);
    if (g_log) fputs(line, g_log);
}

static int step(const char *name, UINT64 packed, UINT64 cls, UINT64 version, UINT64 *rax)
{
    static const char *const names[] = { "ACCEPTED", "REJECTED", "NOHV" };
    char line[96];
    UINT64 r10 = HV_WIRE_SENTINEL;
    int st;

    __try {
        *rax = hv_wire(packed, cls, version, HVWIRE_TAG, &r10, (UINT64)g_by_vmmcall);
    } __except (GetExceptionCode() == EXCEPTION_ILLEGAL_INSTRUCTION ? EXCEPTION_EXECUTE_HANDLER
                                                                    : EXCEPTION_CONTINUE_SEARCH) {
        *rax = 1; /* VMMCALL raised #UD: nobody answered, RAX and R10 are as sent */
    }
    st = r10 == HV_WIRE_ACCEPTED ? ST_ACCEPTED : r10 == HV_WIRE_SENTINEL ? ST_NOHV : ST_REJECTED;
    snprintf(line, sizeof line, "hvwire %s r10=%016llx rax=%016llx %s\n", name, r10, *rax, names[st]);
    emit(line);
    return st;
}

int main(int argc, char **argv)
{
    UINT64 rax_est, rax_diag, rax_ret;
    int est, diag, ret, code;
    const char *result, *path = NULL;
    char line[48];
    int a;

    g_by_vmmcall = 0;
    for (a = 1; a < argc; ++a) {
        if (!strcmp(argv[a], "--vmmcall")) g_by_vmmcall = 1;
        else if (argv[a][0] == '-' || path) { fprintf(stderr, "hvwire: bad argument %s\n", argv[a]); return 1; }
        else path = argv[a];
    }
    g_log = NULL;
    if (path) {
        g_log = fopen(path, "w");
        if (!g_log) fprintf(stderr, "hvwire: cannot open %s\n", path);
    }

    est = step("establish", wire_pack(HV_WIRE_SLOT_SESSION, 0, 0), HV_WIRE_CLASS_DIAG, HV_WIRE_VERSION, &rax_est);
    diag = step("diag", wire_pack(HV_WIRE_SLOT_DIAG, 1, 0), 0, 0, &rax_diag);
    ret = step("retire", wire_pack(HV_WIRE_SLOT_SESSION, 0, 1), HV_WIRE_CLASS_DIAG, HV_WIRE_VERSION, &rax_ret);

    if (est == ST_ACCEPTED && diag == ST_ACCEPTED && ret == ST_ACCEPTED &&
        rax_est == HV_WIRE_ACK && rax_ret == HV_WIRE_ACK) {
        result = "PASS"; code = 0;
    } else if (est == ST_NOHV && diag == ST_NOHV && ret == ST_NOHV) {
        result = "NOHV"; code = 2;
    } else {
        result = "FAIL"; code = 1;
    }
    snprintf(line, sizeof line, "hvwire-v5 result=%s\n", result);
    emit(line);

    fflush(stdout);
    if (g_log && fclose(g_log) != 0) /* fclose flushes */
        fprintf(stderr, "hvwire: log write failed\n");
    return code;
}
