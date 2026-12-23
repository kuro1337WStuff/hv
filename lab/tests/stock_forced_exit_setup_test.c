/* Host test of the host setup in firmware/stock_forced_exit.h: the TPR, PIC,
 * LVT, spurious, divide, VM_CR and gate changes, the timer self-test, the
 * teardown restores, the version/switch refusals, stock_fexit_take, and the
 * APIC mode query.
 *
 * Build:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_forced_exit_setup_test.c /Fobuild\stock_forced_exit_setup_test.obj /Febuild\stock_forced_exit_setup_test.exe
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define STOCK_FEXIT_POLLS (UINT64_C(1) << 16)
#include "../../firmware/stock_forced_exit.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); return 1; } } while (0)

typedef struct Machine {
    uint32_t reg[0x60];
    uint8_t pic[2];
    uint64_t vm_cr;
    uint8_t idt[4096];
    uint64_t clock;
    uint32_t initial;
    uint64_t loaded_at;
    unsigned rate;
    int pending, in_service;
    unsigned windows, eois;
    struct {
        unsigned what;
        uint32_t value;
    } log[256];
    unsigned writes, reads;
    struct {
        const char *line;
        unsigned writes, reads; /* accesses made before the line went out */
    } mark[4];
    unsigned marks;
    int vm_cr_ignored, clock_stopped, count_frozen, no_delivery;
    uint64_t post_late; /* the expired timer is posted this many clock units after it was armed */
    int clock_dies;     /* the clock stands still once the timer is unmasked, and the count reads 0 */
    unsigned step[3], tries; /* clock units per clock read in each rate measurement; 0: 100 */
    /* L1 is descheduled for GAP units: behind the arming, with the count
     * lagging behind the clock by LAG units afterwards; or in the two window
     * passes gap_pass, with the interrupt not posted before pass post_pass */
    int gap_armed;
    uint64_t lag_until;
    unsigned gap_pass[2], post_pass;
    int inject_spurious, inject_stray, inject_nmi, inject_sx;
} Machine;

enum { GAP = 500000, LAG = 2000 };

static Machine machine;

static void cold(Machine *m)
{
    memset(m, 0, sizeof *m);
    m->reg[0x30 / 16] = 0x00050010u;
    m->reg[0x80 / 16] = 0x20u;
    m->reg[0xF0 / 16] = 0x1FFu;
    m->reg[0x320 / 16] = 0x00010000u;
    m->reg[0x330 / 16] = 0x00000031u;
    m->reg[0x340 / 16] = 0x00000400u;
    m->reg[0x350 / 16] = 0x00000700u;
    m->reg[0x360 / 16] = 0x00000400u;
    m->reg[0x370 / 16] = 0x00005032u;
    m->reg[0x3E0 / 16] = 0xBu;
    m->pic[0] = 0xF8u;
    m->pic[1] = 0x8Fu;
    m->vm_cr = 0x8u;
    m->clock = 1000u;
    m->rate = 5u;
    for (unsigned i = 0; i < 4096u; ++i)
        m->idt[i] = (uint8_t)(i * 7u + 3u);
}

static uint32_t mmio_read(void *context, unsigned offset)
{
    Machine *m = context;
    ++m->reads;
    if (offset != 0x390u) return m->reg[offset / 16u];
    if (m->clock_dies && m->clock_stopped) return 0u;
    if (m->clock < m->lag_until) {
        m->clock += 10u;
        return 7u;
    }
    if (!m->clock_stopped) m->clock += 10u;
    if (m->count_frozen && !(m->reg[0x320 / 16] & 0x10000u)) return 1u;
    const uint64_t elapsed = (m->clock - m->loaded_at) * m->rate;
    if (m->initial == 0u) return 0u;
    if (elapsed >= m->initial) {
        if (!(m->reg[0x320 / 16] & 0x10000u)) m->pending = 1;
        return 0u;
    }
    return m->initial - (uint32_t)elapsed;
}

static void mmio_write(void *context, unsigned offset, uint32_t value)
{
    Machine *m = context;
    m->log[m->writes].what = offset;
    m->log[m->writes].value = value;
    ++m->writes;
    if (offset == 0xB0u) {
        ++m->eois;
        m->in_service = 0;
        return;
    }
    if (((offset >= 0x320u && offset <= 0x370u) || (offset >= 0x500u && offset <= 0x570u)) &&
        (m->reg[0xF0 / 16] & 0x100u) == 0u)
        value |= 0x10000u;
    m->reg[offset / 16u] = value;
    if (offset == 0x320u && m->clock_dies && !(value & 0x10000u)) m->clock_stopped = 1;
    if (offset == 0x380u) {
        if (value == 0xFFFFFFFFu) ++m->tries;
        m->initial = value;
        m->loaded_at = m->clock;
    }
}

static uint64_t mmio_clock(void *context)
{
    Machine *m = context;
    const unsigned step = m->tries >= 1u && m->tries <= 3u ? m->step[m->tries - 1u] : 0u;
    if (!m->clock_stopped) m->clock += step ? step : 100u;
    if (m->gap_armed && m->initial && !(m->reg[0x320 / 16] & 0x10000u)) {
        m->gap_armed = 0;
        m->clock += GAP;
        m->lag_until = m->clock + LAG;
    }
    return m->clock;
}

static uint8_t port_in(void *context, uint16_t port)
{
    Machine *m = context;
    return port == 0x21u ? m->pic[0] : m->pic[1];
}

static void port_out(void *context, uint16_t port, uint8_t value)
{
    Machine *m = context;
    m->log[m->writes].what = 0x1000u | (unsigned)port;
    m->log[m->writes].value = value;
    ++m->writes;
    if (port == 0x21u) m->pic[0] = value;
    else m->pic[1] = value;
}

static uint64_t vm_cr_read(void *context)
{
    Machine *m = context;
    return m->vm_cr;
}

static void vm_cr_write(void *context, uint64_t value)
{
    Machine *m = context;
    m->log[m->writes].what = 0x2000u;
    m->log[m->writes].value = (uint32_t)value;
    ++m->writes;
    if (!m->vm_cr_ignored) m->vm_cr = value;
}

static void window(void *context, StockFexitCounts *counts)
{
    Machine *m = context;
    ++m->windows;
    if (m->windows == m->gap_pass[0] || m->windows == m->gap_pass[1]) m->clock += GAP;
    if (m->inject_stray) {
        ++counts->stray;
        counts->vector = 0xF5;
    }
    if (m->inject_nmi) ++counts->nmi;
    if (m->inject_sx) ++counts->sx;
    if (m->inject_spurious) ++counts->spurious;
    if (m->pending && !m->no_delivery && !m->in_service && (m->reg[0x80 / 16] >> 4) < 0xFu &&
        m->clock - m->loaded_at >= m->post_late && m->windows >= m->post_pass) {
        ++counts->taken;
        m->pending = 0;
        m->in_service = 1;
    }
}

static void mark(void *context, const char *line)
{
    Machine *m = context;
    m->mark[m->marks].line = line;
    m->mark[m->marks].writes = m->writes;
    m->mark[m->marks].reads = m->reads;
    ++m->marks;
}

static StockFexitOps machine_ops(Machine *m)
{
    StockFexitOps o = {0};
    o.context = m;
    o.read = mmio_read;
    o.write = mmio_write;
    o.clock = mmio_clock;
    o.in8 = port_in;
    o.out8 = port_out;
    o.vm_cr_read = vm_cr_read;
    o.vm_cr_write = vm_cr_write;
    o.window = window;
    o.mark = mark;
    return o;
}

static uint64_t targets[StockFexitGates];

static void set_targets(void)
{
    for (unsigned i = 0; i < StockFexitGates; ++i)
        targets[i] = UINT64_C(0x1122334455660000) + i;
}

static int find_write(const Machine *m, unsigned what, unsigned from)
{
    for (unsigned i = from; i < m->writes; ++i)
        if (m->log[i].what == what) return (int)i;
    return -1;
}

/* A non-zero EOI is #GP in x2APIC mode: every EOI written so far was 0. */
static int eois_are_zero(const Machine *m)
{
    for (int i = find_write(m, 0xB0, 0); i >= 0; i = find_write(m, 0xB0, (unsigned)i + 1u))
        if (m->log[i].value) return 0;
    return 1;
}

static int check_success(void)
{
    cold(&machine);
    const Machine before = machine;
    StockFexitOps ops = machine_ops(&machine);
    set_targets();
    StockFexit s = {0};
    const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
    CHECK(r == NULL);
    CHECK(machine.reg[0x80 / 16] == 0xE0u);
    CHECK(machine.pic[0] == 0xFFu);
    CHECK(machine.pic[1] == 0xFFu);
    CHECK(machine.reg[0xF0 / 16] == 0x1FFu);
    CHECK(machine.reg[0x330 / 16] == 0x10031u);
    CHECK(machine.reg[0x350 / 16] == 0x10700u);
    CHECK(machine.reg[0x370 / 16] == 0x10032u);
    CHECK(find_write(&machine, 0x340, 0) == -1);
    CHECK(find_write(&machine, 0x360, 0) == -1);
    CHECK(find_write(&machine, 0x400, 0) == -1);
    CHECK(find_write(&machine, 0x500, 0) == -1);
    CHECK(machine.reg[0x3E0 / 16] == 3u);
    CHECK(machine.vm_cr == 0xAu);
    CHECK(machine.log[0].what == 0x80u);
    /* one line before anything is touched, one directly before VM_CR is
     * written, one directly before the timer is unmasked for the self-test */
    CHECK(machine.marks == 3u);
    CHECK(strcmp(machine.mark[0].line, "HV:FEXIT:SETUP:APIC\r\n") == 0);
    CHECK(machine.mark[0].reads == 0u && machine.mark[0].writes == 0u);
    CHECK(strcmp(machine.mark[1].line, "HV:FEXIT:SETUP:VMCR\r\n") == 0);
    CHECK(find_write(&machine, 0x2000, 0) == (int)machine.mark[1].writes);
    CHECK(strcmp(machine.mark[2].line, "HV:FEXIT:SETUP:TEST\r\n") == 0);
    CHECK(machine.log[machine.mark[2].writes].what == 0x320u && machine.log[machine.mark[2].writes].value == 0xF0u);
    CHECK(find_write(&machine, 0xF0, 0) < find_write(&machine, 0x330, 0));
    CHECK(find_write(&machine, 0x320, 0) < find_write(&machine, 0x380, 0));
    CHECK(find_write(&machine, 0x3E0, 0) < find_write(&machine, 0x380, 0));
    const int first_timer = find_write(&machine, 0x320, 0);
    CHECK(first_timer >= 0);
    CHECK(machine.log[(unsigned)first_timer].value == 0x100F0u);
    CHECK(machine.reg[0x320 / 16] == 0xF0u);
    CHECK(machine.reg[0x380 / 16] == 0u);
    CHECK(machine.eois == 1u);
    CHECK(eois_are_zero(&machine));
    CHECK(s.counts.taken == 1);
    CHECK(s.passes == 1u && machine.windows == 1u);
    CHECK(s.test_units >= 1000u && s.test_units < 2000u); /* the one-shot is 100 us */
    CHECK(s.rate.lo <= ((uint64_t)5 << 32));
    CHECK(s.rate.hi >= ((uint64_t)5 << 32));

    for (unsigned i = 0; i < StockFexitGates; ++i) {
        const unsigned v = stock_fexit_gate_vector(i);
        const uint8_t *g = machine.idt + 16u * v;
        const uint64_t back = (uint64_t)g[0]
                            | ((uint64_t)g[1] << 8)
                            | ((uint64_t)g[6] << 16)
                            | ((uint64_t)g[7] << 24)
                            | ((uint64_t)g[8] << 32)
                            | ((uint64_t)g[9] << 40)
                            | ((uint64_t)g[10] << 48)
                            | ((uint64_t)g[11] << 56);
        CHECK(back == targets[i]);
        /* byte 4 is the IST index: 0 for every gate but the NMI's, which keeps its own */
        for (unsigned j = 2; j <= 5; ++j)
            CHECK(g[j] == (j == 4u && v != 2u ? 0u : before.idt[16u * v + j]));
        for (unsigned j = 12; j <= 15; ++j)
            CHECK(g[j] == before.idt[16u * v + j]);
    }
    CHECK(before.idt[16u * 2u + 4u] && before.idt[16u * 30u + 4u]);
    CHECK(s.counts.self == (uint64_t)(uintptr_t)&s.counts);
    CHECK(stock_fexit_gate_vector(0) == 0xF0u);
    CHECK(stock_fexit_gate_vector(15) == 0xFFu);
    CHECK(stock_fexit_gate_vector(16) == 2u);
    CHECK(stock_fexit_gate_vector(17) == 30u);
    for (unsigned v = 0; v < 256u; ++v) {
        if (v == 2u || v == 30u || (v >= 0xF0u && v <= 0xFFu)) continue;
        CHECK(memcmp(machine.idt + 16u * v, before.idt + 16u * v, 16) == 0);
    }

    /* the run ends with a count still running */
    stock_fexit_arm(&s, 5000000, machine.clock);
    CHECK(machine.reg[0x380 / 16] != 0u);
    const unsigned mark = machine.writes;
    stock_fexit_teardown(&s);
    /* the timer is stopped first; the sources come back before TPR lets them through */
    CHECK(machine.log[mark].what == 0x380u && machine.log[mark].value == 0u);
    CHECK(find_write(&machine, 0x80, mark) > find_write(&machine, 0xF0, mark));
    CHECK(find_write(&machine, 0x80, mark) > find_write(&machine, 0x330, mark));
    CHECK(machine.reg[0x80 / 16] == before.reg[0x80 / 16]);
    CHECK(machine.reg[0xF0 / 16] == before.reg[0xF0 / 16]);
    CHECK(machine.reg[0x320 / 16] == before.reg[0x320 / 16]);
    CHECK(machine.reg[0x330 / 16] == before.reg[0x330 / 16]);
    CHECK(machine.reg[0x340 / 16] == before.reg[0x340 / 16]);
    CHECK(machine.reg[0x350 / 16] == before.reg[0x350 / 16]);
    CHECK(machine.reg[0x360 / 16] == before.reg[0x360 / 16]);
    CHECK(machine.reg[0x3E0 / 16] == before.reg[0x3E0 / 16]);
    CHECK(machine.reg[0x370 / 16] == 0x32u);
    CHECK(machine.pic[0] == 0xF8u);
    CHECK(machine.pic[1] == 0x8Fu);
    CHECK(machine.vm_cr == 0x8u);
    CHECK(memcmp(machine.idt, before.idt, 4096) == 0);
    CHECK(machine.reg[0x380 / 16] == 0u);
    CHECK(find_write(&machine, 0x330, mark) < find_write(&machine, 0xF0, mark));
    const unsigned mark2 = machine.writes;
    stock_fexit_teardown(&s);
    CHECK(machine.writes == mark2);
    return 0;
}

static int check_extended(void)
{
    cold(&machine);
    machine.reg[0x30 / 16] = 0x80050010u;
    machine.reg[0x400 / 16] = 0x00020000u;
    machine.reg[0x500 / 16] = 0x40u;
    machine.reg[0x510 / 16] = 0x400u;
    StockFexitOps ops = machine_ops(&machine);
    set_targets();
    StockFexit s = {0};
    const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
    CHECK(r == NULL);
    CHECK(machine.reg[0x500 / 16] == 0x10040u);
    CHECK(find_write(&machine, 0x510, 0) == -1);
    CHECK(find_write(&machine, 0x520, 0) == -1);
    stock_fexit_teardown(&s);
    CHECK(machine.reg[0x500 / 16] == 0x40u);
    return 0;
}

static int check_software_disabled(void)
{
    cold(&machine);
    machine.reg[0xF0 / 16] = 0xFFu;
    machine.reg[0x320 / 16] |= 0x10000u;
    machine.reg[0x330 / 16] |= 0x10000u;
    machine.reg[0x340 / 16] |= 0x10000u;
    machine.reg[0x350 / 16] |= 0x10000u;
    machine.reg[0x360 / 16] |= 0x10000u;
    machine.reg[0x370 / 16] |= 0x10000u;
    StockFexitOps ops = machine_ops(&machine);
    set_targets();
    StockFexit s = {0};
    const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
    CHECK(r == NULL);
    CHECK(machine.reg[0xF0 / 16] == 0x1FFu);
    CHECK(machine.reg[0x320 / 16] == 0xF0u);
    CHECK(find_write(&machine, 0x330, 0) == -1);
    stock_fexit_teardown(&s);
    CHECK(machine.reg[0xF0 / 16] == 0xFFu);
    CHECK(machine.reg[0x320 / 16] == 0x10000u);
    return 0;
}

static int finish_refusal(StockFexit *s)
{
    stock_fexit_teardown(s);
    CHECK(machine.pic[0] == 0xF8u);
    CHECK(machine.reg[0x80 / 16] == 0x20u);
    CHECK(machine.vm_cr == 0x8u);
    for (unsigned i = 0; i < 4096u; ++i)
        CHECK(machine.idt[i] == (uint8_t)(i * 7u + 3u));
    return 0;
}

static int check_refusals(void)
{
    set_targets();

    {
        cold(&machine);
        machine.reg[0x30 / 16] = 0x00040010u;
        StockFexitOps ops = machine_ops(&machine);
        StockFexit s = {0};
        const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
        CHECK(r != NULL);
        CHECK(strcmp(r, "HOST TIMER LVT") == 0);
        CHECK(machine.writes == 0u);
        CHECK(finish_refusal(&s) == 0);
        CHECK(machine.writes == 0u);
    }
    {
        cold(&machine);
        machine.vm_cr_ignored = 1;
        StockFexitOps ops = machine_ops(&machine);
        StockFexit s = {0};
        const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
        CHECK(r != NULL);
        CHECK(strcmp(r, "HOST INIT REDIRECT") == 0);
        CHECK(finish_refusal(&s) == 0);
    }
    {
        cold(&machine);
        machine.rate = 0;
        StockFexitOps ops = machine_ops(&machine);
        StockFexit s = {0};
        const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
        CHECK(r != NULL);
        CHECK(strcmp(r, "HOST TIMER RATE") == 0);
        CHECK(finish_refusal(&s) == 0);
    }
    {
        cold(&machine);
        machine.clock_stopped = 1;
        StockFexitOps ops = machine_ops(&machine);
        StockFexit s = {0};
        const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
        CHECK(r != NULL);
        CHECK(strcmp(r, "HOST TIMER RATE") == 0);
        CHECK(finish_refusal(&s) == 0);
    }
    {
        cold(&machine);
        machine.count_frozen = 1;
        StockFexitOps ops = machine_ops(&machine);
        StockFexit s = {0};
        const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
        CHECK(r != NULL);
        CHECK(strcmp(r, "HOST TIMER") == 0);
        CHECK(machine.windows == 0u);
        CHECK(s.tested && s.passes == 0u && s.test_count == 1u); /* the count did not run down */
        CHECK(finish_refusal(&s) == 0);
    }
    {
        cold(&machine);
        machine.no_delivery = 1;
        StockFexitOps ops = machine_ops(&machine);
        StockFexit s = {0};
        const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
        CHECK(r != NULL);
        CHECK(strcmp(r, "HOST TIMER") == 0);
        CHECK(machine.windows > 16u);
        CHECK(s.test_units >= 2 * STOCK_FEXIT_WAIT_UNITS && s.test_units < 2 * STOCK_FEXIT_WAIT_UNITS + 1000u);
        CHECK(machine.eois == 0u);
        CHECK(finish_refusal(&s) == 0);
    }
    {   /* the reference counter stands still during the self-test: bounded all the same */
        cold(&machine);
        machine.clock_dies = 1;
        StockFexitOps ops = machine_ops(&machine);
        StockFexit s = {0};
        const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
        CHECK(r != NULL);
        CHECK(strcmp(r, "HOST TIMER") == 0);
        CHECK(machine.windows > 16u && machine.windows <= STOCK_FEXIT_POLLS);
        CHECK(finish_refusal(&s) == 0);
    }
    {
        cold(&machine);
        machine.no_delivery = 1;
        machine.inject_spurious = 1;
        StockFexitOps ops = machine_ops(&machine);
        StockFexit s = {0};
        const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
        CHECK(r != NULL);
        CHECK(strcmp(r, "HOST TIMER") == 0);
        CHECK(machine.eois == 0u);
        CHECK(finish_refusal(&s) == 0);
    }
    {
        cold(&machine);
        machine.inject_stray = 1;
        StockFexitOps ops = machine_ops(&machine);
        StockFexit s = {0};
        const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
        CHECK(r != NULL);
        CHECK(strcmp(r, "HOST VECTOR") == 0);
        CHECK(finish_refusal(&s) == 0);
    }
    {
        cold(&machine);
        machine.inject_nmi = 1;
        StockFexitOps ops = machine_ops(&machine);
        StockFexit s = {0};
        const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
        CHECK(r != NULL);
        CHECK(strcmp(r, "PHYSICAL NMI") == 0);
        CHECK(finish_refusal(&s) == 0);
    }
    {
        cold(&machine);
        machine.inject_sx = 1;
        StockFexitOps ops = machine_ops(&machine);
        StockFexit s = {0};
        const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
        CHECK(r != NULL);
        CHECK(strcmp(r, "PHYSICAL INIT") == 0);
        CHECK(finish_refusal(&s) == 0);
    }
    return 0;
}

/* Three measurements of different width: the narrowest is used, wherever it is. */
static int check_narrowest(void)
{
    static const unsigned steps[3][3] = { {300, 100, 200}, {100, 300, 200}, {300, 200, 100} };
    set_targets();
    for (unsigned i = 0; i < 3; ++i) {
        cold(&machine);
        for (unsigned t = 0; t < 3; ++t) machine.step[t] = steps[i][t];
        StockFexitOps ops = machine_ops(&machine);
        StockFexit s = {0};
        CHECK(stock_fexit_setup(&s, &ops, machine.idt, targets) == NULL);
        CHECK(machine.tries == 3u);
        /* 100 units per read give 0.22 %, 200 give 0.42 %, 300 give 0.62 % */
        CHECK(s.rate.hi - s.rate.lo < s.rate.lo / 300u);
        stock_fexit_teardown(&s);
    }
    return 0;
}

/* An outer hypervisor that shows the count at 0 before it posts the interrupt:
 * accepted when that takes 5 ms, HOST TIMER when it takes 40 ms. */
static int check_late_post(void)
{
    set_targets();
    cold(&machine);
    machine.post_late = 50000;
    StockFexitOps ops = machine_ops(&machine);
    StockFexit s = {0};
    CHECK(stock_fexit_setup(&s, &ops, machine.idt, targets) == NULL);
    CHECK(s.passes > 16u && s.passes == machine.windows);
    CHECK(s.test_units >= 50000u && s.test_units < 51000u);
    CHECK(machine.eois == 1u);
    stock_fexit_teardown(&s);

    cold(&machine);
    machine.post_late = 400000;
    StockFexit t = {0};
    const char *r = stock_fexit_setup(&t, &ops, machine.idt, targets);
    CHECK(r != NULL && strcmp(r, "HOST TIMER") == 0);
    CHECK(finish_refusal(&t) == 0);
    return 0;
}

/* A spurious vector does not end the self-test: the timer's comes 5 ms later. */
static int check_spurious_first(void)
{
    set_targets();
    cold(&machine);
    machine.inject_spurious = 1;
    machine.post_late = 50000;
    StockFexitOps ops = machine_ops(&machine);
    StockFexit s = {0};
    CHECK(stock_fexit_setup(&s, &ops, machine.idt, targets) == NULL);
    CHECK(s.counts.spurious > 1 && s.counts.taken == 1);
    CHECK(machine.eois == 1u);
    stock_fexit_teardown(&s);
    return 0;
}

/* L1 loses 50 ms in the self-test. The timer still works, so it is accepted. */
static int check_descheduled(void)
{
    set_targets();
    /* once, behind the arming; the count then still needs 200 us */
    cold(&machine);
    machine.gap_armed = 1;
    StockFexitOps ops = machine_ops(&machine);
    StockFexit s = {0};
    CHECK(stock_fexit_setup(&s, &ops, machine.idt, targets) == NULL);
    CHECK(s.passes == 1u && s.test_units >= GAP + LAG);
    stock_fexit_teardown(&s);

    /* twice, in the first and in the second round of 16 passes; the interrupt
     * is there from the third round on */
    cold(&machine);
    machine.gap_pass[0] = 3;
    machine.gap_pass[1] = 20;
    machine.post_pass = 33;
    StockFexit t = {0};
    CHECK(stock_fexit_setup(&t, &ops, machine.idt, targets) == NULL);
    CHECK(t.passes == 33u);
    stock_fexit_teardown(&t);
    return 0;
}

static int check_take(void)
{
    cold(&machine);
    StockFexitOps ops = machine_ops(&machine);
    set_targets();
    StockFexit s = {0};
    const char *r = stock_fexit_setup(&s, &ops, machine.idt, targets);
    CHECK(r == NULL);

    unsigned eois = machine.eois;
    unsigned windows = machine.windows;
    machine.pending = 1;
    CHECK(stock_fexit_take(&s, NULL) == StockFexitTookTimer);
    CHECK(machine.eois == eois + 1u);
    CHECK(machine.windows == windows + 1u);

    eois = machine.eois;
    windows = machine.windows;
    CHECK(stock_fexit_take(&s, NULL) == StockFexitTookNothing);
    CHECK(machine.eois == eois);
    CHECK(machine.windows == windows + 16u);

    machine.pending = 0;
    machine.inject_spurious = 1;
    eois = machine.eois;
    CHECK(stock_fexit_take(&s, NULL) == StockFexitTookSpurious);
    CHECK(machine.eois == eois);
    machine.inject_spurious = 0;

    CHECK(stock_fexit_took_stop(StockFexitTookTimer) == NULL);
    CHECK(stock_fexit_took_stop(StockFexitTookSpurious) == NULL);
    CHECK(stock_fexit_took_stop(StockFexitTookNothing) != NULL);
    CHECK(strcmp(stock_fexit_took_stop(StockFexitTookNothing), "INTR NOT TAKEN") == 0);
    CHECK(stock_fexit_took_stop(StockFexitTookStray) != NULL);
    CHECK(strcmp(stock_fexit_took_stop(StockFexitTookStray), "HOST VECTOR") == 0);
    CHECK(stock_fexit_took_stop(StockFexitTookNmi) != NULL);
    CHECK(strcmp(stock_fexit_took_stop(StockFexitTookNmi), "PHYSICAL NMI") == 0);
    CHECK(stock_fexit_took_stop(StockFexitTookInit) != NULL);
    CHECK(strcmp(stock_fexit_took_stop(StockFexitTookInit), "PHYSICAL INIT") == 0);

    /* an NMI in the first pass and the timer in the second: the timer's
     * interrupt is taken too and gets its EOI, and the NMI is named */
    machine.inject_nmi = 1;
    machine.pending = 1;
    machine.post_pass = machine.windows + 2u;
    eois = machine.eois;
    windows = machine.windows;
    CHECK(stock_fexit_take(&s, NULL) == StockFexitTookNmi);
    CHECK(machine.windows == windows + 2u);
    CHECK(machine.eois == eois + 1u && !machine.pending);
    machine.inject_nmi = 0;

    /* where processors kick each other the NMIs are handed on, those of this
     * call only, and the interrupt beside them decides */
    int64_t nmis = 7;
    machine.inject_nmi = 1;
    machine.pending = 1;
    machine.post_pass = machine.windows + 2u;
    CHECK(stock_fexit_take(&s, &nmis) == StockFexitTookTimer && nmis == 2);
    CHECK(stock_fexit_take(&s, &nmis) == StockFexitTookNothing && nmis == 16);
    machine.inject_nmi = 0;
    machine.pending = 1;
    CHECK(stock_fexit_take(&s, &nmis) == StockFexitTookTimer && nmis == 0);

    machine.inject_stray = 1;
    machine.pending = 1;
    eois = machine.eois;
    CHECK(stock_fexit_take(&s, NULL) == StockFexitTookStray);
    CHECK(machine.eois == eois + 1u);
    machine.inject_stray = 0;

    /* the counts are totals: what one call found neither ends nor decides the
     * next one, which finds the timer alone and only in its second pass */
    static const StockFexitTook found[] = { StockFexitTookNmi, StockFexitTookStray, StockFexitTookInit };
    int *const inject[] = { &machine.inject_nmi, &machine.inject_stray, &machine.inject_sx };
    for (unsigned i = 0; i < 3u; ++i) {
        *inject[i] = 1;
        machine.pending = 1;
        CHECK(stock_fexit_take(&s, NULL) == found[i]);
        *inject[i] = 0;
        machine.pending = 1;
        machine.post_pass = machine.windows + 2u;
        windows = machine.windows;
        CHECK(stock_fexit_take(&s, NULL) == StockFexitTookTimer);
        CHECK(machine.windows == windows + 2u);
    }
    machine.pending = 0;
    return 0;
}

/* A processor other than the first, as an INIT and the start-up leave it
 * (Table 16-2, p. 1125): entries masked, but the eight extended ones 0, which
 * is unmasked with vector 0; TPR and divide 0; APIC enabled; VM_CR.R_INIT set.
 * It has no 8259 and may not print. */
static StockFexitOps other_processor(void)
{
    cold(&machine);
    machine.reg[0x30 / 16] = 0x80050010u;
    machine.reg[0x400 / 16] = 0x00080007u;
    machine.reg[0x80 / 16] = 0;
    machine.reg[0x3E0 / 16] = 0;
    for (unsigned at = 0x320; at <= 0x370; at += 16) machine.reg[at / 16] = 0x00010000u;
    machine.vm_cr = 0xAu;
    set_targets();
    StockFexitOps ops = machine_ops(&machine);
    ops.in8 = NULL;
    ops.out8 = NULL;
    ops.mark = NULL;
    return ops;
}

static int other_is_silent(void)
{
    CHECK(find_write(&machine, 0x1021, 0) == -1 && find_write(&machine, 0x10a1, 0) == -1);
    CHECK(machine.pic[0] == 0xF8u && machine.pic[1] == 0x8Fu);
    CHECK(find_write(&machine, 0x2000, 0) == -1 && machine.vm_cr == 0xAu);
    CHECK(!machine.marks);
    for (unsigned at = 0x500; at <= 0x570; at += 16) CHECK(machine.reg[at / 16] == 0x10000u);
    return 0;
}

/* Its setup, and the end of its timer: count 0, entry masked, nothing given
 * back, and an exit that was taken but not accounted for is counted once. */
static int check_other(void)
{
    StockFexitOps ops = other_processor();
    StockFexit s = {0};
    stock_fexit_retire(&s); /* it never came to its setup: no ops yet */
    CHECK(!s.installed && !machine.writes);

    CHECK(stock_fexit_setup(&s, &ops, machine.idt, targets) == NULL);
    CHECK(s.step == 3u && s.counts.taken == 1);
    if (other_is_silent()) return 1;
    stock_fexit_arm(&s, 5000000, machine.clock);
    stock_fexit_left(&s, 0x1234);
    const unsigned from = machine.writes;
    stock_fexit_retire(&s);
    CHECK(machine.writes == from + 2u);
    CHECK(machine.log[from].what == 0x380u && machine.log[from].value == 0u);
    CHECK(machine.log[from + 1u].what == 0x320u && machine.log[from + 1u].value == 0x100F0u);
    CHECK(!s.armed && !s.counting && !s.left && s.exits == 1u && s.first[0].rip == 0x1234u);
    stock_fexit_retire(&s);
    CHECK(s.exits == 1u);
    if (other_is_silent()) return 1;

    /* refused: what the first processor will print is in the record */
    ops = other_processor();
    machine.no_delivery = 1;
    StockFexit t = {0};
    const char *r = stock_fexit_setup(&t, &ops, machine.idt, targets);
    CHECK(r && strcmp(r, "HOST TIMER") == 0);
    CHECK(t.step == 3u && t.tested && t.passes && t.test_units >= 2u * STOCK_FEXIT_WAIT_UNITS);
    stock_fexit_retire(&t);
    CHECK(machine.reg[0x380 / 16] == 0u && machine.reg[0x320 / 16] == 0x100F0u);
    return other_is_silent();
}

typedef struct {
    uint64_t pml4e0, pdpte3;
    unsigned reads;
} Tables;

static uint64_t tables(void *ctx, uint64_t table_pa, unsigned index)
{
    Tables *t = ctx;
    ++t->reads;
    if (table_pa == 0x1000u && index == 0u) return t->pml4e0;
    if (table_pa == 0x2000u && index == 3u) return t->pdpte3;
    return 0;
}

static int check_apic_mode(void)
{
    Tables t;
    t.pml4e0 = 0x2003u;
    t.pdpte3 = 0xC0000083u;
    t.reads = 0;
    int x2 = 0;
    uint64_t base = 0;
    const char *r;

    r = stock_fexit_apic_mode(0xFEE00100u, tables, &t, 0x1000u, 0x20u, 0xD00u, UINT64_C(1) << 40, &x2, &base);
    CHECK(r != NULL);
    CHECK(strcmp(r, "HOST APIC DISABLED") == 0);

    t.reads = 0;
    r = stock_fexit_apic_mode(0xFEE00900u, tables, &t, 0x1000u, 0x20u, 0xD00u, UINT64_C(1) << 40, &x2, &base);
    CHECK(r == NULL);
    CHECK(x2 == 0);
    CHECK(base == 0xFEE00000u);
    CHECK(t.reads > 0u);

    t.reads = 0;
    r = stock_fexit_apic_mode(0xFEE00D00u, tables, &t, 0x1000u, 0x20u, 0xD00u, UINT64_C(1) << 40, &x2, &base);
    CHECK(r == NULL);
    CHECK(x2 == 1);
    CHECK(t.reads == 0u);

    t.pdpte3 = 0;
    r = stock_fexit_apic_mode(0xFEE00900u, tables, &t, 0x1000u, 0x20u, 0xD00u, UINT64_C(1) << 40, &x2, &base);
    CHECK(r != NULL);
    CHECK(strcmp(r, "HOST APIC UNMAPPED") == 0);

    t.pdpte3 = 0xC0000081u;
    r = stock_fexit_apic_mode(0xFEE00900u, tables, &t, 0x1000u, 0x20u, 0xD00u, UINT64_C(1) << 40, &x2, &base);
    CHECK(r != NULL);
    CHECK(strcmp(r, "HOST APIC UNMAPPED") == 0);
    return 0;
}

int main(void)
{
    if (check_success()) return 1;
    if (check_extended()) return 1;
    if (check_software_disabled()) return 1;
    if (check_refusals()) return 1;
    if (check_narrowest()) return 1;
    if (check_late_post()) return 1;
    if (check_spurious_first()) return 1;
    if (check_descheduled()) return 1;
    if (check_other()) return 1;
    if (check_take()) return 1;
    if (check_apic_mode()) return 1;
    printf("stock forced exit setup: PASS\n");
    return 0;
}
