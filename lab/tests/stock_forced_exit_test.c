/* Host test of the pure parts of firmware/stock_forced_exit.h: the deadline
 * query over the guest APIC timer and RTC, the timer rate bracket, the
 * delay and initial count, and the arm/fired/disarm state machine.
 *
 * Build:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_forced_exit_test.c /Fobuild\stock_forced_exit_test.obj /Febuild\stock_forced_exit_test.exe
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_forced_exit.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); return 1; } } while (0)

typedef struct {
    uint64_t clock;
    unsigned writes;
    uint32_t last_offset;
    uint32_t last_value;
    unsigned clock_reads;
} FakeOps;

static void fake_write(void *context, unsigned offset, uint32_t value)
{
    FakeOps *f = context;
    f->last_offset = offset;
    f->last_value = value;
    ++f->writes;
}

static uint64_t fake_clock(void *context)
{
    FakeOps *f = context;
    ++f->clock_reads;
    return f->clock;
}

static StockXapic apic_base(void)
{
    StockXapic a = STOCK_XAPIC_COLD;
    a.svr = 0x1ff;
    a.lvt = 0x40;
    a.divide = 0xB;
    a.initial = 1000000;
    a.load_ns = 500000;
    a.last_ns = 600000;
    return a;
}

static Q35LowRam rtc_off(void)
{
    Q35LowRam ram = {0};
    return ram;
}

static Q35LowRam rtc_on(void)
{
    Q35LowRam ram = {0};
    ram.cmos[0x0b] = 0x42;
    ram.cmos_written[0x0b] = 1;
    return ram;
}

static StockIoapic irq8_unmasked(void)
{
    StockIoapic io = {0};
    io.redir[16] = 0x28;
    return io;
}

static int check_deadline(void)
{
    const uint64_t now = 600000;

    {   /* 1: RTC off */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_off();
        StockIoapic io = irq8_unmasked();
        CHECK(stock_fexit_deadline(&a, &ram, &io, 0, now) == 1500000);
    }
    {   /* 2: RTC earlier */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_on();
        StockIoapic io = irq8_unmasked();
        CHECK(stock_fexit_deadline(&a, &ram, &io, 1200000, now) == 1200000);
    }
    {   /* 3: RTC later */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_on();
        StockIoapic io = irq8_unmasked();
        CHECK(stock_fexit_deadline(&a, &ram, &io, 1700000, now) == 1500000);
    }
    {   /* 4: APIC masked, RTC off */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_off();
        StockIoapic io = irq8_unmasked();
        a.lvt = 0x10040;
        CHECK(stock_fexit_deadline(&a, &ram, &io, 0, now) == 0);
    }
    {   /* 5: APIC software disabled, RTC off */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_off();
        StockIoapic io = irq8_unmasked();
        a.svr = 0xff;
        CHECK(stock_fexit_deadline(&a, &ram, &io, 0, now) == 0);
    }
    {   /* 6: APIC one-shot spent, RTC off */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_off();
        StockIoapic io = irq8_unmasked();
        a.last_ns = 1600000;
        CHECK(stock_fexit_deadline(&a, &ram, &io, 0, now) == 0);
    }
    {   /* 7: APIC stopped, RTC off */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_off();
        StockIoapic io = irq8_unmasked();
        a.initial = 0;
        CHECK(stock_fexit_deadline(&a, &ram, &io, 0, now) == 0);
    }
    {   /* 8: APIC masked, RTC later */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_on();
        StockIoapic io = irq8_unmasked();
        a.lvt = 0x10040;
        CHECK(stock_fexit_deadline(&a, &ram, &io, 1700000, now) == 1700000);
    }
    {   /* 9: APIC masked, RTC on but IRQ8 masked in the I/O APIC */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_on();
        StockIoapic io = irq8_unmasked();
        a.lvt = 0x10040;
        io.redir[16] = 0x10028;
        CHECK(stock_fexit_deadline(&a, &ram, &io, 1700000, now) == 0);
    }
    {   /* 10: APIC masked, RTC on but IRQ8 vector below 16 */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_on();
        StockIoapic io = irq8_unmasked();
        a.lvt = 0x10040;
        io.redir[16] = 0x0f;
        CHECK(stock_fexit_deadline(&a, &ram, &io, 1700000, now) == 0);
    }
    {   /* 11: APIC masked, PIE clear */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_off();
        StockIoapic io = irq8_unmasked();
        a.lvt = 0x10040;
        ram.cmos[0x0b] = 0x02;
        ram.cmos_written[0x0b] = 1;
        CHECK(stock_fexit_deadline(&a, &ram, &io, 1700000, now) == 0);
    }
    {   /* 12: APIC masked, RTC rate 0 in register A */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_on();
        StockIoapic io = irq8_unmasked();
        a.lvt = 0x10040;
        ram.cmos[0x0a] = 0x20;
        ram.cmos_written[0x0a] = 1;
        CHECK(stock_fexit_deadline(&a, &ram, &io, 1700000, now) == 0);
    }
    {   /* 13: APIC masked, RTC on and not yet sampled is due now */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_on();
        StockIoapic io = irq8_unmasked();
        a.lvt = 0x10040;
        CHECK(stock_fexit_deadline(&a, &ram, &io, 0, now) == now);
    }
    {   /* 14: APIC on, RTC on and due now beats the APIC deadline */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_on();
        StockIoapic io = irq8_unmasked();
        CHECK(stock_fexit_deadline(&a, &ram, &io, 0, now) == 600000);
    }
    {   /* 15: periodic APIC */
        StockXapic a = apic_base();
        Q35LowRam ram = rtc_off();
        StockIoapic io = irq8_unmasked();
        a.lvt = 0x20040;
        a.last_ns = 1600000;
        CHECK(stock_fexit_deadline(&a, &ram, &io, 0, now) == 2500000);
    }
    return 0;
}

static int check_rate(void)
{
    const uint64_t F32 = (uint64_t)1 << 32;
    StockFexitRate r;

    /* 1: upper bound one count above the exact rate, lower bound rounded down */
    r = (StockFexitRate){0, 0};
    CHECK(stock_fexit_rate(1000, 0xFFFFFFFFu, 1002, 101003, 0xFFFFFFFFu - 500000u, 101007, &r) == 1);
    CHECK(r.hi == (500001 * F32) / 100000 + 1);
    CHECK(r.lo == (500000 * F32) / 100008);
    CHECK(r.lo < 5 * F32);

    /* 2: upper bound rounded up */
    r = (StockFexitRate){0, 0};
    CHECK(stock_fexit_rate(0, 1000000, 0, 300001, 900000, 300001, &r) == 1);
    CHECK(r.hi == (100001 * F32) / 300000 + 1);
    CHECK(r.lo == (100000 * F32) / 300002);

    /* 3: count did not fall */
    r = (StockFexitRate){0, 0};
    CHECK(stock_fexit_rate(0, 100000, 0, 100000, 100000, 100000, &r) == 0);

    /* 4: count reached zero */
    r = (StockFexitRate){0, 0};
    CHECK(stock_fexit_rate(0, 100000, 0, 100000, 0, 100000, &r) == 0);

    /* 5: readings too close */
    r = (StockFexitRate){0, 0};
    CHECK(stock_fexit_rate(0, 100000, 1000, 1001, 50000, 2000, &r) == 0);

    /* 6: wider than 1 % */
    r = (StockFexitRate){0, 0};
    CHECK(stock_fexit_rate(0, 20000, 500, 10501, 10000, 11000, &r) == 0);

    /* 7: just inside 1 % */
    r = (StockFexitRate){0, 0};
    CHECK(stock_fexit_rate(0, 2000000, 200, 100201, 1000000, 100900, &r) == 1);
    return 0;
}

/* Counts gone at time t (thousandths of a 100 ns unit) for a timer of num/den
 * counts per unit whose steps have the phase `ahead` (thousandths of a count). */
static uint64_t gone(uint64_t t, uint64_t num, uint64_t den, uint64_t ahead)
{
    return (t * num + ahead * den) / (den * 1000);
}

/* Both clock reads of a pair return the same value, so the count's own step is
 * all that hi has beside the clock's: over 1000 phases of the clock and
 * several of the count, hi is never below the true rate. */
static int check_rate_phases(void)
{
    static const struct { uint64_t num, den; } rates[] = { {625, 100}, {5, 1}, {1, 16} };
    static const uint64_t ahead[] = { 0, 250, 500, 990 };
    for (unsigned i = 0; i < 3; ++i) for (unsigned k = 0; k < 4; ++k) for (uint64_t phase = 0; phase < 1000; ++phase) {
        const uint64_t first = phase, second = 100000 * 1000 + (999 - phase) % 7;
        StockFexitRate r = {0, 0};
        CHECK(stock_fexit_rate(first / 1000,
                               0xFFFFFFFFu - (uint32_t)gone(first, rates[i].num, rates[i].den, ahead[k]), first / 1000,
                               second / 1000,
                               0xFFFFFFFFu - (uint32_t)gone(second, rates[i].num, rates[i].den, ahead[k]), second / 1000,
                               &r) == 1);
        CHECK(r.hi >= (rates[i].num << 32) / rates[i].den);
    }
    return 0;
}

static int check_count(void)
{
    const uint64_t F32 = (uint64_t)1 << 32;

    CHECK(STOCK_FEXIT_FLOOR_NS == 200000);
    CHECK(STOCK_FEXIT_SLICE_NS == 100000000);

    /* stock_fexit_delay */
    CHECK(stock_fexit_delay(10000000, 4000000) == 6000000);
    CHECK(stock_fexit_delay(10000001, 4000000) == 6000100);
    CHECK(stock_fexit_delay(4000100, 4000000) == 200000);
    CHECK(stock_fexit_delay(100, 4000000) == 200000);
    CHECK(stock_fexit_delay(4000000000, 0) == 100000000);

    /* stock_fexit_count */
    CHECK(stock_fexit_count(1000000, 5 * F32) == 50000);
    CHECK(stock_fexit_count(200000, F32 / 3) == 667);
    CHECK(stock_fexit_count(200000, 1) == 1);
    CHECK(stock_fexit_count(100000000, (uint64_t)100000 << 32) == 0xFFFFFFFF);
    CHECK(stock_fexit_count(100000000, ((uint64_t)4000 << 32) + F32 / 2) == 4000500000);
    return 0;
}

static int check_arm(void)
{
    const uint64_t F32 = (uint64_t)1 << 32;
    const uint64_t epoch = 7000;
    FakeOps f = {0};
    StockFexitOps ops = { .context = &f, .write = fake_write, .clock = fake_clock };
    StockFexit s = {0};
    StockFexitHit hit;
    unsigned w;

    f.clock = 7000 + 40000;
    s.ops = &ops;
    s.rate.hi = 5 * F32;
    s.rate.lo = 4 * F32; /* a count written from the lower bound fires early and fails case 2 */

    /* 1: nothing armed and deadline 0: nothing touched */
    stock_fexit_arm(&s, 0, epoch);
    CHECK(f.writes == 0);
    CHECK(f.clock_reads == 0);

    /* 2: first arm */
    stock_fexit_arm(&s, 10000000, epoch);
    CHECK(f.writes == 1);
    CHECK(f.last_offset == 0x380);
    CHECK(f.last_value == 300000);
    CHECK(s.armed == 10000000);
    CHECK(s.arms == 1);
    CHECK(f.clock_reads == 1);

    /* 3: same deadline again: unchanged */
    stock_fexit_arm(&s, 10000000, epoch);
    CHECK(f.writes == 1);
    CHECK(f.clock_reads == 1);

    /* 4: new deadline */
    stock_fexit_arm(&s, 9000000, epoch);
    CHECK(f.writes == 2);
    CHECK(f.last_value == 250000);

    /* 5: no deadline stops the timer */
    stock_fexit_arm(&s, 0, epoch);
    CHECK(f.writes == 3);
    CHECK(f.last_value == 0);
    CHECK(s.armed == 0);
    CHECK(s.arms == 2);

    /* 6: disarmed again: no write */
    stock_fexit_arm(&s, 0, epoch);
    CHECK(f.writes == 3);

    /* 7: fired late; the clock sample of the exit records the lateness */
    stock_fexit_arm(&s, 9000000, epoch);
    stock_fexit_sampled(&s, 9000000);
    CHECK(s.maxlate == 0);
    stock_fexit_sampled(&s, 9000300);
    hit = stock_fexit_fired(&s, 9000300);
    CHECK(hit.deadline == 9000000);
    CHECK(hit.late == 300);
    CHECK(hit.early == 0);
    CHECK(s.armed == 0);
    CHECK(s.maxlate == 300);
    CHECK(s.early == 0);
    CHECK(s.stale == 0);

    /* 8: one-shot spent, re-arm of the same deadline writes again */
    w = f.writes;
    stock_fexit_arm(&s, 9000000, epoch);
    CHECK(f.writes == w + 1);

    /* 9: fired early */
    stock_fexit_sampled(&s, 8999000);
    hit = stock_fexit_fired(&s, 8999000);
    CHECK(hit.early == 1000);
    CHECK(hit.late == 0);
    CHECK(s.early == 1);
    CHECK(s.maxlate == 300);

    /* 9a: that interrupt was an earlier count's, and the count written for the
     * deadline still runs: without a deadline it is stopped, once */
    w = f.writes;
    stock_fexit_arm(&s, 0, epoch);
    CHECK(f.writes == w + 1 && f.last_offset == 0x380 && f.last_value == 0);
    stock_fexit_disarm(&s);
    CHECK(f.writes == w + 1);

    /* 10: fired with nothing armed: no deadline, so no lateness */
    stock_fexit_sampled(&s, 9999999);
    hit = stock_fexit_fired(&s, 9999999);
    CHECK(hit.deadline == 0);
    CHECK(hit.late == 0);
    CHECK(s.stale == 1);
    CHECK(s.maxlate == 300);

    /* 11: smaller lateness does not lower maxlate */
    stock_fexit_arm(&s, 9000000, epoch);
    stock_fexit_sampled(&s, 9000100);
    hit = stock_fexit_fired(&s, 9000100);
    CHECK(s.maxlate == 300);

    /* 11a: printing took 20000 ns, up to 9020000. A deadline that fell due
     * meanwhile is late from the end of the print, one that was late before
     * also by that part, and one behind the print as if there had been none.
     * The last three: another processor printed, and this one's reading is
     * behind the end of the print or behind its start. */
    {
        static const struct { uint64_t armed, now, late; } rows[] = {
            { 9010000, 9020700, 700 }, { 8999000, 9020700, 1700 }, { 9020500, 9020700, 200 },
            { 9020000, 9020700, 700 }, { 9000000, 9020700, 700 },
            { 9010000, 9015000, 0 }, { 8999000, 9015000, 1000 }, { 8999000, 8999500, 500 } };
        for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
            StockFexit p = {0};
            p.armed = rows[i].armed;
            stock_fexit_printed(&p, 9000000, 9020000);
            stock_fexit_sampled(&p, rows[i].now);
            CHECK(p.maxlate == rows[i].late);
            hit = stock_fexit_fired(&p, rows[i].now);
            CHECK(hit.late == rows[i].late);
        }
    }

    /* 11b: the same print and the wait of an INTR exit for the board lock. Of
     * the print only the part between the two readings is no wait: the whole
     * of it, its rest when it began first, and what a reading behind the
     * printer's leaves; nothing of a print before or behind the wait. */
    {
        static const struct { uint64_t from, to, wait; } rows[] = {
            { 8999000, 9020700, 1700 }, { 9000050, 9020102, 102 }, { 8996700, 9016600, 3300 },
            { 9005000, 9015000, 0 }, { 9030000, 9030500, 500 }, { 8990000, 8990400, 400 } };
        for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
            StockFexit p = {0};
            stock_fexit_printed(&p, 9000000, 9020000);
            stock_fexit_waited(&p, rows[i].from, rows[i].to);
            CHECK(p.lockwait == rows[i].wait);
        }
    }

    /* 12: disarm stops the timer; a second disarm writes nothing */
    stock_fexit_arm(&s, 9000000, epoch);
    stock_fexit_disarm(&s);
    CHECK(f.last_value == 0);
    CHECK(s.armed == 0);
    w = f.writes;
    stock_fexit_disarm(&s);
    CHECK(f.writes == w);
#if HV_DBG_COUNTERS
    /* 13: a count for another deadline goes over the armed one only if that
     * has passed and its interrupt was not taken */
    CHECK(s.over == 0);
    stock_fexit_arm(&s, 5000000, epoch);
    f.clock = epoch + 49999;
    stock_fexit_arm(&s, 6000000, epoch);
    CHECK(s.over == 0);
    f.clock = epoch + 60000;
    stock_fexit_arm(&s, 7000000, epoch);
    CHECK(s.over == 1);
    f.clock = epoch + 70000;
    hit = stock_fexit_fired(&s, 7000000);
    stock_fexit_arm(&s, 8000000, epoch);
    CHECK(s.over == 1);

    /* 14: the most an interrupt came early; a smaller one does not lower it */
    CHECK(s.earlymax == 1000);
    hit = stock_fexit_fired(&s, 7999900);
    CHECK(hit.early == 100 && s.earlymax == 1000);
    stock_fexit_arm(&s, 9000000, epoch);
    hit = stock_fexit_fired(&s, 8000000);
    CHECK(s.earlymax == 1000000);
#endif
    (void)hit;
    return 0;
}

/* The cover of the board's one RTC, one call after the other on one record. */
static int check_cover(void)
{
    static const struct { uint32_t self; uint64_t rtc_ns; int timekeeper; uint64_t arms; uint32_t holder; } rows[] = {
        { 0, 5000, 0, 5000, 1 }, /* free: vCPU 0 takes it */
        { 1, 5000, 0, 0, 1 },    /* the same edge: one processor is enough */
        { 1, 9000, 0, 0, 1 },    /* the holder still ends its run for the edge before */
        { 0, 9000, 0, 9000, 1 }, /* the holder's next entry */
        { 1, 4000, 0, 4000, 2 }, /* the RTC went off and on again, faster */
        { 1, 0, 0, 0, 0 },       /* the holder finds it off and does not keep the cover */
        { 0, 7000, 0, 7000, 1 }, /* so another one is armed when it is on again */
        { 0, 8000, 1, 0, 0 },    /* a waiting processor polls the clock */
        { 2, 8000, 0, 8000, 3 } };
    StockFexitCover c = {0};
    for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
        CHECK(stock_fexit_cover(&c, rows[i].self, rows[i].rtc_ns, rows[i].timekeeper) == rows[i].arms);
        CHECK(c.holder == rows[i].holder && (!rows[i].arms || c.ns == rows[i].arms));
    }
    stock_fexit_uncover(&c, 1);
    CHECK(c.holder == 3u);
    stock_fexit_uncover(&c, 2);
    CHECK(!c.holder);
    CHECK(stock_fexit_sooner(0, 0) == 0 && stock_fexit_sooner(0, 7) == 7 && stock_fexit_sooner(7, 0) == 7);
    CHECK(stock_fexit_sooner(7, 9) == 7 && stock_fexit_sooner(9, 7) == 7);
    return 0;
}

int main(void)
{
    if (check_cover()) return 1;
    if (check_deadline()) return 1;
    if (check_rate()) return 1;
    if (check_rate_phases()) return 1;
    if (check_count()) return 1;
    if (check_arm()) return 1;
    puts("stock forced exit: PASS");
    return 0;
}
