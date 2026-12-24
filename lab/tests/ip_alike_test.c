/* Host test of firmware/ip_alike.h: one good processor, and then each thing that may be wrong
 * with it alone, each with the name it has to have.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_alike_test.c */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_alike.h"

static int bad;
static void want(int line, const char *got, const char *name)
{
    if (got == name || (got && name && !strcmp(got, name))) return;
    fprintf(stderr, "line %d: failed: %s instead of %s\n", line, got ? got : "OK", name ? name : "OK");
    ++bad;
}
#define WANT(got, name) want(__LINE__, got, name)

static IpAlike good(void)
{
    IpAlike p;
    memset(&p, 0, sizeof p);
    p.msr[IpAlikeEfer] = 0x500;
    p.msr[IpAlikePat] = 0x0007040600070406;
    p.msr[IpAlikeApic] = 0xfee00800;
    p.admit.svm_edx = 1u << 7; /* decode assists */
    p.apic = 3;
    return p;
}

static void alone(void)
{
    IpAlike p = good();
    WANT(ip_alike_alone(&p, 0), 0);
    WANT(ip_alike_alone(&p, 1), 0);
    p.refused = "ADMIT NO SVM";
    p.msr[IpAlikeEfer] |= 1 << 12;
    WANT(ip_alike_alone(&p, 0), "ADMIT NO SVM"); /* the first reason is the one that is said */
    p = good(); p.msr[IpAlikeEfer] |= 1 << 12; WANT(ip_alike_alone(&p, 0), "SVM IN USE");
    for (unsigned bit = 0; bit < 64; ++bit) {
        p = good();
        p.msr[IpAlikeSyscfg] = UINT64_C(1) << bit;
        WANT(ip_alike_alone(&p, 0), bit == 24 ? "SNP ON" : bit == 23 || bit == 26 ? "MEMORY ENCRYPTION ON" : 0);
    }
    for (unsigned type = 0; type < 8; ++type) {
        p = good();
        p.msr[IpAlikePat] = (p.msr[IpAlikePat] & ~UINT64_C(7)) | type;
        WANT(ip_alike_alone(&p, 0), type == 6 ? 0 : "HOST PAT");
        p = good();
        p.msr[IpAlikePat] |= (uint64_t)type << 24; /* one processor alone maps no APIC page */
        WANT(ip_alike_alone(&p, 0), 0);
        WANT(ip_alike_alone(&p, 1), type ? "HOST PAT" : 0);
    }
    p = good(); p.msr[IpAlikeApic] = 0xfee00000;
    WANT(ip_alike_alone(&p, 1), "ADMIT APIC OFF"); WANT(ip_alike_alone(&p, 0), 0);
    p = good(); p.admit.svm_edx = 0; WANT(ip_alike_alone(&p, 1), "ADMIT NO DECODE ASSISTS");
    for (unsigned bit = 0; bit < 64; ++bit) { /* SmmLock is bit 0, and an open SMM refuses nothing */
        p = good();
        p.msr[IpAlikeHwcr] = UINT64_C(1) << bit;
        WANT(ip_alike_smm_open(&p) ? "OPEN" : 0, bit ? "OPEN" : 0);
        WANT(ip_alike_alone(&p, 1), 0);
    }
}

static void same(void)
{
    /* Every byte that ip_join() compares. SPEC_CTRL is not among them: each has its own. */
    static const struct { size_t at, bytes; const char *name; } field[] = {
#define F(member, name) {offsetof(IpAlike, member), sizeof ((IpAlike *)0)->member, name}
        F(admit.svm_ecx, "PROCESSOR DIFFERS"), F(admit.svm_edx, "PROCESSOR DIFFERS"),
        F(admit.guest_spec_ctrl, "PROCESSOR DIFFERS"), F(admit.invlpgb, "PROCESSOR DIFFERS"),
        F(admit.larger_rap, "PROCESSOR DIFFERS"), F(admit.unlocked, "PROCESSOR DIFFERS"),
        F(cpu.efer, "PROCESSOR DIFFERS"), F(cpu.phys_limit, "PROCESSOR DIFFERS"), F(cpu.svm_lock, "PROCESSOR DIFFERS"),
        F(cpu.tsc_ratio, "PROCESSOR DIFFERS"), F(cpu.tsc_adjust, "PROCESSOR DIFFERS"),
        F(cpu.mtrr_pairs, "PROCESSOR DIFFERS"), F(cpu.mtrr_fixed, "PROCESSOR DIFFERS"), F(edx1, "PROCESSOR DIFFERS"),
        F(eax8, "PROCESSOR DIFFERS"), F(ebx1f, "PROCESSOR DIFFERS"), F(facts, "PROCESSOR DIFFERS"),
        F(type_msr, "PROCESSOR MEMORY TYPES"), F(admit.spec_ctrl, 0), F(apic, 0), F(type_value, 0)};
#undef F
    const IpAlike first = good();
    IpAlike p = good();
    WANT(ip_alike_same(&p, &first), 0);
    for (unsigned i = 0; i < sizeof field / sizeof field[0]; ++i)
        for (size_t b = 0; b < field[i].bytes; ++b) {
            p = good();
            ((unsigned char *)&p)[field[i].at + b] ^= 0x10;
            const char *got = ip_alike_same(&p, &first);
            if (got != field[i].name && (!got || !field[i].name || strcmp(got, field[i].name))) {
                fprintf(stderr, "field %u byte %u: ", i, (unsigned)b);
                WANT(got, field[i].name);
            }
        }
    for (unsigned bit = 0; bit < 64; ++bit) { /* the flags below bit 12 are each one's own: BSC is bit 8 */
        p = good();
        p.msr[IpAlikeApic] ^= UINT64_C(1) << bit;
        WANT(ip_alike_same(&p, &first), bit >= 12 && bit < 52 ? "APIC BASE MOVED" : 0);
    }
}

static void tsc(void)
{
    WANT(ip_alike_tsc(1000, 1000, 2000), 0);
    WANT(ip_alike_tsc(1000, 1500, 2000), 0);
    WANT(ip_alike_tsc(1000, 2000, 2000), 0);
    WANT(ip_alike_tsc(1000, 999, 2000), "PROCESSOR TSC");
    WANT(ip_alike_tsc(1000, 2001, 2000), "PROCESSOR TSC");
    WANT(ip_alike_tsc(1000, 0, 2000), "PROCESSOR TSC");
    WANT(ip_alike_tsc(UINT64_MAX - 5, 3, 10), 0); /* over the wrap */
    WANT(ip_alike_tsc(UINT64_MAX - 5, 11, 10), "PROCESSOR TSC");
}

static void roster(void)
{
    static const uint32_t madt[] = {4, 0, 2, 6}, other_order[] = {0, 2, 4, 6}, stranger[] = {0, 2, 4, 8}, twice[] = {0, 2, 4, 4};
    static const char *const no = "PROCESSORS NOT ALL HERE";
    WANT(ip_alike_roster(madt, 4, other_order, 4), 0);
    WANT(ip_alike_roster(madt, 1, madt, 1), 0);
    WANT(ip_alike_roster(madt, 4, other_order, 3), no);
    WANT(ip_alike_roster(madt, 3, other_order, 4), no);
    WANT(ip_alike_roster(madt, 4, stranger, 4), no);
    WANT(ip_alike_roster(madt, 4, twice, 4), no);

    uint32_t ids[] = {4, 0, 2, 6};
    WANT(ip_alike_first(ids, 4, 2), 0);
    if (ids[0] != 2 || ids[1] != 0 || ids[2] != 4 || ids[3] != 6) WANT("ORDER", 0);
    WANT(ip_alike_first(ids, 4, 2), 0);
    if (ids[0] != 2 || ids[2] != 4) WANT("ORDER", 0);
    WANT(ip_alike_first(ids, 4, 5), "PROCESSOR NOT IN MADT");
    WANT(ip_alike_first(ids, 3, 6), "PROCESSOR NOT IN MADT");
    if (ids[0] != 2 || ids[3] != 6) WANT("ORDER", 0);
}

int main(void)
{
    alone();
    same();
    tsc();
    roster();
    if (bad) return 1;
    printf("ip_alike: passed\n");
    return 0;
}
