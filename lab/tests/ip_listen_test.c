/** @file Host test of firmware/ip_listen.h with a small model of the processor: how a guest that gets
 * interrupts runs while its hypervisor listens. The model is written from AMD APM vol. 2 (24593 Rev.
 * 3.46), physical pp. 992, 1008, 1018-1019, 1241 and 1244, and not from the header.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_listen_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_listen.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n", __LINE__, #e); return 1; } } while (0)
static __declspec(align(4096)) uint8_t vmcb[4096], before[4096];
static void put(unsigned at, uint32_t v) { memcpy(vmcb + at, &v, 4); }
static uint32_t get(unsigned at) { uint32_t v; memcpy(&v, vmcb + at, 4); return v; }
enum { Tpr = 0x0f };
static const uint32_t Others = 1u << 28 | 1u << 31 | 1u << 1;

static void fresh(void)
{
    memset(vmcb, 0, sizeof vmcb);
    put(0x008, 1u << 30); put(0x00c, Others); put(0x010, 1); put(0x058, 1); put(0x060, Tpr); put(0x090, 1);
    put(0x4d0, 1u << 12 | 1u << 10 | 1u << 8);
    memcpy(before, vmcb, sizeof vmcb);
}

/** The guest: `open` says for each step of time whether it can take an interrupt, `comes` whether one
 * arrives. It has raised its TPR all the time, which holds no virtual interrupt back that ignores it. */
typedef struct { unsigned now, taken, waits; } Guest;
/** Run until an exit. @return its code; 0: the time is over. */
static unsigned run(Guest *g, const char *open, const char *comes)
{
    for (; open[g->now]; ++g->now) {
        if (comes[g->now] == '1') { g->waits = 1; }
        if (open[g->now] != '1') continue;
        if (g->waits) {                                       /* the physical one comes first (p. 1019) */
            if (get(0x00c) & 1) return 0x60;                  /* and is left pending (p. 992) */
            g->waits = 0;
            ++g->taken;
            continue;                                         /* its handler runs */
        }
        if (!(get(0x060) >> 8 & 1)) continue;
        if (!(get(0x060) >> 20 & 1)) continue;                /* V_TPR holds it back (p. 1018) */
        if (get(0x00c) >> 4 & 1) return 0x64;
        return 1;                                             /* it got into the guest */
    }
    return 0;
}

static int check_turns(void)
{
    static const struct { int line; const char *open, *comes; unsigned taken, exits; } row[] = {
        {__LINE__, "1111111111", "0000000000", 0, 0},         /* no interrupt, no exit */
        {__LINE__, "1111111111", "0010000000", 1, 2},
        {__LINE__, "1111111111", "1010101010", 5, 10},
        {__LINE__, "1100001111", "0010000000", 1, 2},         /* it cannot take it at first */
        {__LINE__, "1110000011", "0010100000", 2, 2},         /* another one while the handler runs gets in behind it */
    };
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        Guest g = {0};
        IpListen now = IpListenNo;
        unsigned exits = 0, code;
        fresh();
        ip_listen_set(vmcb, &now, IpListenIntr);
        for (;;) {
            const uint32_t debug = get(0x00c) & ~1u;          /* what ip_debug_entry() leaves */
            put(0x00c, debug);
            ip_listen_entry(vmcb, &now);
            const char *why = ip_entry_gate(vmcb, 1u << 11, 1, 0, now);
            if (why) { printf("line %d: failed: %s\n", row[i].line, why); return 1; }
            code = run(&g, row[i].open, row[i].comes);
            if (code == 1) { printf("line %d: failed: the guest got a virtual interrupt\n", row[i].line); return 1; }
            if (!code) break;
            ++exits;
            if (exits > 20 || !ip_listen_exit(vmcb, &now, code)) { printf("line %d: failed: exit %X\n", row[i].line, code); return 1; }
        }
        if (g.taken != row[i].taken || exits != row[i].exits || (get(0x060) & 0xff) != Tpr) {
            printf("line %d: failed: %u interrupts taken, %u exits\n", row[i].line, g.taken, exits);
            return 1;
        }
        ip_listen_set(vmcb, &now, IpListenNo);
        CHECK(now == IpListenNo && !memcmp(vmcb, before, sizeof vmcb));
    }
    return 0;
}

/** Whose is an exit? One of the other step, or of nobody who listens, is somebody else's. */
static int check_whose(void)
{
    static const struct { int line; IpListen now; unsigned code; int ours; IpListen then; } row[] = {
        {__LINE__, IpListenNo, 0x60, 0, IpListenNo}, {__LINE__, IpListenNo, 0x64, 0, IpListenNo},
        {__LINE__, IpListenIntr, 0x60, 1, IpListenReady}, {__LINE__, IpListenIntr, 0x64, 0, IpListenIntr},
        {__LINE__, IpListenReady, 0x64, 1, IpListenIntr}, {__LINE__, IpListenReady, 0x60, 0, IpListenReady},
        {__LINE__, IpListenIntr, 0x61, 0, IpListenIntr}, {__LINE__, IpListenReady, 0x72, 0, IpListenReady},
    };
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        IpListen now = IpListenNo;
        fresh();
        ip_listen_set(vmcb, &now, row[i].now);
        const int ours = ip_listen_exit(vmcb, &now, row[i].code);
        if (ours != row[i].ours || now != row[i].then) { printf("line %d: failed: %d, step %d\n", row[i].line, ours, now); return 1; }
    }
    /* The entry that resumes a hit has the intercept of INTR for itself. It stays, and the virtual
     * interrupt goes: it would come before the instruction. */
    static const IpListen step[] = {IpListenNo, IpListenIntr, IpListenReady};
    for (unsigned i = 0; i < 3; ++i) for (unsigned resumes = 0; resumes < 2; ++resumes) {
        IpListen now = IpListenNo;
        fresh();
        ip_listen_set(vmcb, &now, step[i]);
        put(0x00c, (get(0x00c) & ~1u) | resumes);
        put(0x570, resumes ? 1u << 16 | 1u << 9 : 0);
        ip_listen_entry(vmcb, &now);
        CHECK(now == (step[i] == IpListenReady && resumes ? IpListenIntr : step[i]));
        CHECK((int)(get(0x00c) & 1) == (resumes || step[i] == IpListenIntr) && !ip_entry_gate(vmcb, 1u << 11, 1, (int)resumes, now));
        CHECK((int)(get(0x060) >> 8 & 1) == (now == IpListenReady));
    }
    return 0;
}

int main(void)
{
    if (check_turns() || check_whose()) return 1;
    puts("ip_listen: at most two exits for an interrupt, none is lost, and nothing is left behind");
    return 0;
}
