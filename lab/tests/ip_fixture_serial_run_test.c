/* Host test of check_looks() in firmware/ip_fixture_serial.c as it is, with fast and slow timers: from 0.3 to 80 ms for
 * an interrupt, as ip_fixture_serial.h says. 15 ms were seen beneath VMware.
 *
 * The looks are the real ones of firmware/ip_serial.h, on the board of ip_serial_board.h. Made here are the time, the
 * timer, the two exits of each interrupt (ip_listen.h) and the calls of the guest (ip_call.h). One processor.
 *
 * Built as order-late, which has to end in ORDERS TOO LATE at every rate. With /DHV_IP_ORDERS=2 it is the good image,
 * which has to pass, and with /DHV_IP_ORDERS=7 order-often, which has to end in ORDERS LOOKS.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC [/DHV_IP_ORDERS=2] lab\tests\ip_fixture_serial_run_test.c */
#include <intrin.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#define HV_INPLACE 1
#define HV_WIRE 0
#ifndef HV_IP_ORDERS
#define HV_IP_ORDERS 6
#endif
static uint64_t msr_read(uint32_t msr);
static void msr_write(uint32_t msr, uint64_t value);
#define __readmsr(msr) msr_read(msr)
#define __writemsr(msr, value) msr_write(msr, value)
#include "../../firmware/hv_config.h"
#include "../../firmware/ip_fixture_blocks.h"
#include "../../firmware/ip_fixture_serial.h"
#include "ip_serial_board.h"

static uint64_t time_now(void) { return ticks; }
#undef __rdtsc /* the board's names its `ticks`, which is another thing in the fixture */
#define __rdtsc() time_now()
#define ticks fixture_ticks
#pragma warning(push)
#pragma warning(disable : 4459 4702) /* names of the board in the fixture; dl_main() has no way back */
#include "../../firmware/ip_fixture_serial.c"
#pragma warning(pop)
#undef ticks

enum { ExitTicks = 50, CallTicks = 20 }; /* 5 and 2 us */
static uint8_t memory[3 * DlCpuBytes]; /* two blocks, and what their alignment takes */
static uint64_t period, due; /* of the timer */
static jmp_buf stopped;
static char stop_name[33];

__declspec(noreturn) static void lost(const char *why)
{
    printf("failed: %s\n", why);
    exit(1);
}
/** 1Bh: on, x2APIC mode. */
static uint64_t msr_read(uint32_t msr)
{
    if (msr != 0x1b) lost("an MSR that nobody reads");
    return 0xfee00c00;
}
static void msr_write(uint32_t msr, uint64_t value)
{
    if (msr == 0x838) due = ticks + period; /* the initial count */
    else if (msr != 0x80b || value) lost("an MSR that nobody writes");
}
static void exits_with(uint8_t code)
{
    ticks += ExitTicks;
    one.vmcb[0x070] = code;
    if (code != 0x81 && board.hears) ++board.heard.listened;
    leaves();
}
/** The guest waits in sf_idle(): each interrupt exits, its handler runs, and the end of the handler exits. */
void dl_go(DlHead *head, const uint64_t entry[5])
{
    SfCpu *me = (SfCpu *)head;
    DlTrap *frame = (DlTrap *)((uint8_t *)head + DlStackAt);
    if (entry[0] != shared(SfIdleAt)) lost("a program that does not only wait");
    while (me->wait) {
        if ((int64_t)(due - ticks) > 0) ticks = due;
        exits_with(0x60);
        frame->vector = DlVector;
        dl_trap(frame);
        exits_with(0x64);
    }
}
void dl_gates(void) {}
void dl_end(void) {}
void dl_enter(void) {}
void fx_gates(void) {}
void sg_load(const uint8_t *gdtr, const uint8_t *idtr, uint64_t tss) { (void)gdtr; (void)idtr; (void)tss; }

uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    const uint64_t text[4] = {a, b, c, d};
    uint64_t value = 0, n = 0;
    ticks += CallTicks;
    switch (op) {
    case IpCallText: break;
    case IpCallStop:
        memcpy(stop_name, text, sizeof text);
        longjmp(stopped, 1);
    case IpCallAsk:
        if (a != IpAskClock) lost("a question that nobody answers");
        value = ticks;
        break;
    case IpCallPort: /* as ip_host.h has it */
        for (unsigned i = 0; i < b; ++i)
            if (board.port.in_count < sizeof board.port.in) board.port.in[board.port.in_count++] = (uint8_t)(a >> 8 * i);
        for (; n < 7 && board.port.out_next < board.port.out_count; ++n) value |= (uint64_t)board.port.out[board.port.out_next++] << 8 * n;
        if (board.port.out_next == board.port.out_count) board.port.out_next = board.port.out_count = 0;
        value |= n << 56;
        break;
    default: lost("a call that nobody knows");
    }
    exits_with(0x81);
    return value;
}

/** A session, and check_looks() in it. @return the name of the stop; NULL: it has passed. */
static const char *looks_at(uint64_t units)
{
    board_new(0);
    board.cpus = 1;
    memset(memory, 0, sizeof memory);
    period = units;
    base = (uint64_t)memory;
    cpus = 1;
    window = 1;
    number = 0;
    while (!board.hears) exits_with(0x60); /* the first exit of a machine has begun it long ago */
    if (setjmp(stopped)) return stop_name;
    begin_session(IpSerialHello);
    check_looks();
    return 0;
}

int main(void)
{
    const char *const want = HV_IP_ORDERS == 6 ? "ORDERS TOO LATE" : HV_IP_ORDERS == 7 ? "ORDERS LOOKS" : "no stop";
    unsigned rates = 0;
    for (uint64_t units = 3000; units <= 800000; units += units / 32, ++rates) {
        const char *const end = looks_at(units), *const got = end ? end : "no stop";
        if (strcmp(got, want)) {
            printf("failed: %s and not %s, with %.2f ms for an interrupt\n", got, want, units / 1e4);
            return 1;
        }
    }
    printf("ip_fixture_serial_run: %s with each of %u timers\n", want, rates);
    return 0;
}
