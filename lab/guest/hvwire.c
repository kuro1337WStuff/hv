/* hvwire.c - user-mode client for the diagnostic wire v5 (contract:
 * firmware\stock_hypercall.h). Establishes a DIAG session, issues one diag
 * operation, retires the session, and reports whether a hypervisor answered.
 * Usage: hvwire.exe [log-path]
 * Exit code: 0 PASS, 1 FAIL, 2 NOHV. */
#include <stdio.h>

typedef unsigned long long UINT64;
typedef unsigned int UINT32;

#define HV_WIRE_SENTINEL     0x4856523353454e54ull
#define HV_WIRE_ACCEPTED     0x4856523341435054ull
#define HV_WIRE_ACK          0x32535348ull
#define HV_WIRE_VERSION      5ull
#define HV_WIRE_SLOT_SESSION 12u
#define HV_WIRE_SLOT_DIAG    32u
#define HV_WIRE_CLASS_DIAG   0x10u
#define HVWIRE_TAG           0x48565754ull /* "HVWT" */

UINT64 hv_wire(UINT64 rcx_packed, UINT64 rdx_class, UINT64 r8_version,
               UINT64 r11_tag, UINT64 *out_r10);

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

static void emit(const char *line)
{
    fputs(line, stdout);
    if (g_log) fputs(line, g_log);
}

static int step(const char *name, UINT64 packed, UINT64 cls, UINT64 version, UINT64 *rax)
{
    static const char *const names[] = { "ACCEPTED", "REJECTED", "NOHV" };
    char line[96];
    UINT64 r10 = 0;
    int st;

    *rax = hv_wire(packed, cls, version, HVWIRE_TAG, &r10);
    st = r10 == HV_WIRE_ACCEPTED ? ST_ACCEPTED : r10 == HV_WIRE_SENTINEL ? ST_NOHV : ST_REJECTED;
    snprintf(line, sizeof line, "hvwire %s r10=%016llx rax=%016llx %s\n", name, r10, *rax, names[st]);
    emit(line);
    return st;
}

int main(int argc, char **argv)
{
    UINT64 rax_est, rax_diag, rax_ret;
    int est, diag, ret, code;
    const char *result;
    char line[48];

    if (argc > 1) {
        g_log = fopen(argv[1], "w");
        if (!g_log) fprintf(stderr, "hvwire: cannot open %s\n", argv[1]);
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
