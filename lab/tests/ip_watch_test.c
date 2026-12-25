/* Host test of firmware/ip_watch.h: which ends of a watch are told, whose watch a processor may lift, what goes
 * down with it, and the flush behind each MOV CR3 in W. The map, the watch and the sites are the real ones. The
 * lock, the gate and the log are made here, and note what is asked of them. Offsets and bits are written here from
 * AMD APM vol. 2 (24593 Rev. 3.46), physical pp. 995, 1014, 1017 and 1247-1249, not taken from the headers.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_watch_test.c */
#include <intrin.h>
#include <malloc.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_mov_store.h"
#include "../../firmware/ip_view.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
#define OK(x) do { if (x) return 1; } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

/* ---- what ip_host.h, ip_processors.h and ip_breakpoint.h give it ---- */
typedef struct { uint8_t vmcb[0x1000]; uint32_t index; IpBank bank; IpViewCpu view; } IpCpu;
typedef struct {
    struct { uint32_t svm_edx; } admit;
    struct { uint64_t phys_limit; } cpu;
    uint64_t apic;
    uint32_t cpus;
    IpMap map;
    IpView view;
    IpDebugList sites;
    volatile long watch_lines;
} IpHv;
static IpHv board, *ip_hv = &board;
static IpCpu me;
static IpMapCpu kinds;

static char steps[64];          /* t: lock taken, c: gate closed, g: given back, G: that with a flush for all, f: own flush */
static char told[0x10000];      /* the log */
static int held, wrong, leaves; /* wrong: a line while others wait for the lock; leaves: an INIT comes in the wait */
static void (*meanwhile)(void); /* what others do while this processor waits for the lock */

static void step(char what) { const size_t n = strlen(steps); if (n + 1 < sizeof steps) steps[n] = what; }
static int ip_map_take(IpCpu *c, int quit)
{
    (void)c;
    if (meanwhile) meanwhile();
    if (quit && leaves) return 0;
    held = 1;
    step('t');
    return 1;
}
static void ip_map_close(IpCpu *c) { (void)c; wrong += !held; step('c'); }
static void ip_map_give(int changed) { wrong += !held; held = 0; step(changed ? 'G' : 'g'); }
static void ip_flush(IpCpu *c) { c->vmcb[0x05c] = 3; step('f'); }
static const IpMapCpu *ip_types(IpCpu *c) { (void)c; return &kinds; }
static int ip_gets_line(uint32_t n) { return n <= 32 || !(n & (n - 1)); }
static void ip_out(const char *text) { wrong += held; strcat_s(told, sizeof told, text); }
static void ip_field(const char *name, uint64_t value)
{
    char digits[17];
    ip_out(name);
    snprintf(digits, sizeof digits, "%016llX", (unsigned long long)value);
    ip_out(digits);
}
static void ip_site_line(const IpCpu *c, const char *what, unsigned site, const IpDebugSite *was, const char *why)
{
    (void)c;
    ip_out("SITE:"); ip_out(what); ip_field("=", site); ip_field(":ID=", (uint64_t)was->id); ip_out(":"); ip_out(why); ip_out("\r\n");
}
static const char *ip_done(IpCpu *c, uint64_t next) { return ip_exit_done(c->vmcb, next, 0); }
#include "../../firmware/ip_watch.h"

/* ---- a machine: 1 TiB of WB memory, with the block at 40000000h and what is shown for it behind ---- */
enum { Block = 0x40000000, BlockBytes = 0x800000 };
#define TOP UINT64_C(0x123456000)
#define APIC UINT64_C(0xfee00000)
static const uint64_t one[2] = {TOP, 0}, other[2] = {TOP + 0x3000, 0};
static uint64_t *tables;

static void put(unsigned at, uint64_t value) { memcpy(me.vmcb + at, &value, 8); }
static uint64_t get(unsigned at) { uint64_t value; memcpy(&value, me.vmcb + at, 8); return value; }
static int fresh(uint32_t cpus)
{
    IpMapHidden hidden = {Block, BlockBytes, Block + BlockBytes};
    uint32_t msr;
    memset(&board, 0, sizeof board);
    memset(&me, 0, sizeof me);
    memset(&kinds, 0, sizeof kinds);
    memset(steps, 0, sizeof steps);
    told[0] = 0;
    held = wrong = leaves = 0;
    meanwhile = 0;
    ip_map_cpu_init(&kinds, 0x2fd3fbff, 0x3028, 0, 0x0007040600070406ull);
    for (unsigned i = 0; (msr = ip_map_cpu_msr(&kinds, i)) != 0; ++i)
        ip_map_cpu_set(&kinds, msr, msr == 0xfe ? 0x508 : msr == 0x2ff ? 0xc06 : msr >= 0x250 && msr <= 0x26f ? 0x0606060606060606ull : 0);
    if (!tables) tables = _aligned_malloc(BlockBytes, 4096);
    CHECK(tables);
    memset(tables, 0, BlockBytes);
    StockNptPool pool = {.virt = tables, .phys = Block, .pages = BlockBytes >> 12};
    CHECK(!ip_map_build(&board.map, &kinds, &hidden, 1, pool));
    board.admit.svm_edx = 1 << 7; /* decode assists */
    board.cpu.phys_limit = UINT64_C(1) << 40;
    board.cpus = cpus;
    board.apic = cpus > 1 ? APIC : 0;
    return 0;
}
static void enter(void) { (void)ip_view_enter(me.vmcb, &board.map, &board.view, &me.view); }
static unsigned lines(const char *what)
{
    unsigned n = 0;
    for (const char *at = told; (at = strstr(at, what)) != 0; ++at) ++n;
    return n;
}
static int last_is(const char *start) /* the last line of the log */
{
    const char *at = told, *line = told;
    while ((at = strchr(at, '\n')) != 0 && at[1]) line = ++at;
    return !strncmp(line, start, strlen(start));
}

/* ---- the line ---- */
/* Orders are told 32 times and then at powers of two. An end that nobody has ordered is told always. */
static int check_told(void)
{
    OK(fresh(2));
    for (unsigned n = 1; n <= 16; ++n) {
        CHECK(!ip_watch(&me, one, IpViewOverOrder) && !ip_watch(&me, 0, IpViewOverOrder));
        CHECK(lines("HV:IP:WATCH:ON:") == n && lines("HV:IP:WATCH:OFF=ORDER:") == n);
    }
    CHECK(!ip_watch(&me, one, IpViewOverOrder) && lines("HV:IP:WATCH:") == 32);
    enter();
    CHECK(!ip_watch(&me, 0, IpViewOverOutside) && lines("HV:IP:WATCH:") == 33);
    CHECK(last_is("HV:IP:WATCH:OFF=OUTSIDE:ID=0000000000000021:CPU=0000000000000000:N=0000000000000022:PROCESS=0000000123456000:"
                  "SECOND=0000000000000000:PAGES="));
    CHECK(!ip_watch(&me, one, IpViewOverOrder) && !ip_watch(&me, 0, IpViewOverSession));
    CHECK(lines("HV:IP:WATCH:") == 34 && last_is("HV:IP:WATCH:OFF=SESSION:ID=0000000000000023:CPU=0000000000000000:N=0000000000000024:"));
    while (board.watch_lines < 63) {
        CHECK(!ip_watch(&me, one, IpViewOverOrder));
        if (board.watch_lines < 63) CHECK(!ip_watch(&me, 0, IpViewOverOrder) && lines("HV:IP:WATCH:") == 34);
    }
    CHECK(!ip_watch(&me, 0, IpViewOverOrder) && lines("HV:IP:WATCH:") == 35 && !wrong);
    return 0;
}

/* ---- whose watch, and what goes with it ---- */
static void another_watch(void) /* on another processor: the watch of before is over, and there is a new one */
{
    BOOLEAN flush;
    unsigned site;
    meanwhile = 0;
    (void)ip_view_end(&board.map, &board.view, IpViewOverOrder, &flush);
    (void)ip_view_disarm(&board.sites);
    (void)ip_view_begin(&board.map, &kinds, &board.view, other, &flush);
    (void)ip_view_arm(&board.view, &board.sites, other[0], 3, 0x1000, &site);
}
static int check_outside(void)
{
    OK(fresh(2));
    CHECK(!ip_watch(&me, one, IpViewOverOrder));
    enter();
    CHECK(me.view.id == 1);
    /* It has counted for watch 1. By the time it has the lock there is another one, which stays, with its site. */
    memset(steps, 0, sizeof steps);
    meanwhile = another_watch;
    CHECK(is(ip_watch(&me, 0, IpViewOverOutside), "VIEW NONE"));
    CHECK(board.view.id == 3 && board.view.top[0] == other[0] && !board.view.over && board.sites.site[0].armed);
    CHECK(!strcmp(steps, "tcg") && lines("HV:IP:WATCH:") == 1 && board.watch_lines == 1);
    /* Behind the next entry it counts for the new one, and may lift that. An order and the end of a session
     * mean whichever watch there is. */
    enter();
    CHECK(me.view.id == 3 && !ip_watch(&me, 0, IpViewOverOutside) && board.view.over == IpViewOverOutside && !board.view.top[0]);
    CHECK(is(ip_watch(&me, 0, IpViewOverOutside), "VIEW NONE") && is(ip_watch(&me, 0, IpViewOverOrder), "VIEW NONE"));
    static const IpViewOver any[2] = {IpViewOverOrder, IpViewOverSession};
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(!ip_watch(&me, one, IpViewOverOrder) && me.view.id != board.view.id);
        CHECK(!ip_watch(&me, 0, any[i]) && board.view.over == (uint32_t)any[i]);
    }
    CHECK(!wrong);
    return 0;
}
static int check_sites(void)
{
    unsigned view, plain;
    OK(fresh(2));
    CHECK(!ip_watch(&me, one, IpViewOverOrder));
    CHECK(!ip_view_arm(&board.view, &board.sites, TOP, 3, 0x1000, &view) && !ip_debug_arm(&board.sites, TOP, 3, 0x2000, &plain));
    memset(steps, 0, sizeof steps);
    told[0] = 0;
    CHECK(!ip_watch(&me, 0, IpViewOverOrder) && !strcmp(steps, "tcGf"));
    CHECK(!board.sites.site[view].armed && board.sites.site[view].down == IpDebugDownView && board.sites.site[plain].armed);
    CHECK(lines("SITE:") == 1 && !strncmp(told, "SITE:DOWN=0000000000000000:ID=0000000000000001:WATCH ENDED\r\nHV:IP:WATCH:OFF=ORDER:", 82));
    CHECK(!wrong);
    return 0;
}

/* ---- refusals, and an INIT in the wait: nothing has changed ---- */
static int check_refusals(void)
{
    static const uint64_t apic[2] = {APIC, 0}, second[2] = {TOP, APIC};
    OK(fresh(2));
    board.admit.svm_edx = ~(1u << 7);
    CHECK(is(ip_watch(&me, one, IpViewOverOrder), "VIEW NO DECODE ASSISTS"));
    board.admit.svm_edx = 1 << 7;
    CHECK(is(ip_watch(&me, apic, IpViewOverOrder), "VIEW PAGE") && is(ip_watch(&me, second, IpViewOverOrder), "VIEW PAGE") && !steps[0]);
    leaves = 1;
    CHECK(!ip_watch(&me, one, IpViewOverOrder) && !steps[0]);
    leaves = 0;
    /* One processor has no page of an APIC in `apic`, and nobody to wait for. There the memory type tells. */
    OK(fresh(1));
    CHECK(!ip_watch(&me, one, IpViewOverOrder) && !strcmp(steps, "tGf") && !ip_watch(&me, 0, IpViewOverOrder));
    ip_map_cpu_set(&kinds, 0x200, APIC); /* 2 MiB of UC */
    ip_map_cpu_set(&kinds, 0x201, 0xffffe00800);
    memset(steps, 0, sizeof steps);
    CHECK(is(ip_watch(&me, apic, IpViewOverOrder), "VIEW PAGE") && !strcmp(steps, "tg"));
    CHECK(!board.view.top[0] && board.view.number == 2 && lines("HV:IP:WATCH:") == 2 && !wrong);
    return 0;
}

/* ---- MOV CR3 in W ---- */
static int flushed(void) { const int is_so = me.vmcb[0x05c] == 3; me.vmcb[0x05c] = 0; return is_so; }
static int check_cr3(void)
{
    enum { Rip = 0x401000 };
    OK(fresh(2));
    CHECK(!ip_watch(&me, one, IpViewOverOrder));
    ip_view_sync(&board.map, &board.view);
    enter();
    put(0x410, UINT64_C(1) << 25); /* CS.L */
    put(0x4d0, 0x1500);            /* EFER: SVME, LMA, LME */
    put(0x550, TOP);
    put(0x070, 0x400); put(0x080, TOP);
    CHECK(ip_view_fault(me.vmcb, &board.map, &board.view, &me.view) == IpViewGoes);
    /* The intercept comes before the flush that belongs to the write (p. 998), so that one is lost. It has to come from
     * here, also where the table and the root stay: a guest that has changed an entry asks for it so (pp. 622-623). */
    put(0x578, Rip);
    me.vmcb[0x05c] = 0;
    me.bank.rbx = TOP | 0x18;
    CHECK(!ip_exit_cr3(&me, UINT64_C(1) << 63 | 3, Rip + 3) && get(0x550) == (TOP | 0x18) && get(0x578) == Rip + 3);
    CHECK(me.view.in && me.view.seen.same == 1 && get(0x0b0) == board.view.table[0]);
    CHECK(flushed());
    me.bank.r9 = board.cpu.phys_limit; /* it cannot be formed: #GP(0) at the instruction */
    CHECK(!ip_exit_cr3(&me, UINT64_C(1) << 63 | 9, Rip + 7) && get(0x0a8) == 0x80000b0d && get(0x578) == Rip + 3);
    CHECK(get(0x550) == (TOP | 0x18) && me.view.in);
    put(0x0a8, 0);
    me.bank.rcx = 0x5000;
    CHECK(!ip_exit_cr3(&me, UINT64_C(1) << 63 | 1, Rip + 6) && get(0x550) == 0x5000 && get(0x578) == Rip + 6);
    CHECK(flushed() && !me.view.in && me.view.seen.out == 1 && get(0x0b0) == board.map.root);
    put(0x410, 0); /* 32-bit code: the upper half of the register does not count */
    me.bank.rcx = 0xabcd00006000;
    CHECK(!ip_exit_cr3(&me, UINT64_C(1) << 63 | 1, Rip + 9) && get(0x550) == 0x6000);
    return 0;
}

int main(void)
{
    if (check_told() || check_outside() || check_sites() || check_refusals() || check_cr3()) return 1;
    puts("ip_watch: all checks passed");
    return 0;
}
