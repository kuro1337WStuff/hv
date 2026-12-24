/** @file Host test of firmware/ip_reset.h on boards made here: one whose reset register is
 * the command port of its SMM, one with port CF9h, and ones on which a way does not work. A
 * reset leaves the function by longjmp; the board looks at GIF at every reading of the TSC.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_reset_test.c */
#include <intrin.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n", __LINE__, #e); return 1; } } while (0)

enum { Hz = 1000000, Step = 1000 }; /* a reading of the TSC costs a millisecond */
static struct {
    uint64_t now;
    int gif;
    uint16_t smi_port;              /* 0: none. Its handler resets the board... */
    uint64_t smi_takes;             /* ...so long after it was entered; 0: never */
    int cf9;                        /* CF9h works */
    uint64_t handler_at;            /* when the handler was entered, 0: not */
    int pending;                    /* an SMI that GIF = 0 holds back */
    uint64_t closed;                /* readings with GIF = 0 while a wait is on */
    char did[128];                  /* what was said and written, in order */
} m;
static jmp_buf reset;

static void note(const char *text) { strcat_s(m.did, sizeof m.did, text); }
static void smi(void)
{
    if (m.pending && m.gif && !m.handler_at) m.handler_at = m.now;
}
static uint64_t tsc(void)
{
    m.now += Step;
    if (!m.gif) ++m.closed;
    smi();
    /* The handler waits for this processor too, which has to be able to come. */
    if (m.handler_at && m.smi_takes && m.gif && m.now - m.handler_at >= m.smi_takes) longjmp(reset, 1);
    return m.now;
}
static void out(uint16_t port, uint8_t value)
{
    char text[32];
    sprintf_s(text, sizeof text, "%X=%X%s ", port, value, m.gif ? "" : "!");
    note(text);
    if (port == m.smi_port && value == 0xbe) { m.pending = 1; smi(); }
    if (port == 0xcf9 && value == 6 && m.cf9) longjmp(reset, 1);
}
#define IP_CLOCK_TSC() tsc()
#define IP_RESET_OUT(port, value) out(port, value)
#define IP_RESET_GIF(open) (void)(m.gif = (open))
#include "../../firmware/ip_reset.h"

static const IpClock second = {.hz = Hz};
/* The line of the hypervisor may end a window of its own: GIF is 0 behind it. */
static void say(const char *way, uint16_t port, uint8_t value)
{
    (void)port; (void)value;
    note(way); note(" ");
    m.gif = 0;
}
static IpResetSay voice = say;
/** @return 1 if the board was reset. */
static int run(uint16_t port, uint8_t value, uint16_t smi_port, uint64_t smi_takes, int cf9)
{
    memset(&m, 0, sizeof m);
    m.now = 5;
    m.smi_port = smi_port; m.smi_takes = smi_takes; m.cf9 = cf9;
    if (setjmp(reset)) return 1;
    ip_reset_ports(&second, port, value, voice);
    return 0;
}

int main(void)
{
    /* The command port of SMM: also when the handler takes its time. */
    CHECK(run(0xb2, 0xbe, 0xb2, 1, 0) && !strcmp(m.did, "FADT B2=BE "));
    CHECK(run(0xb2, 0xbe, 0xb2, 4 * Hz, 0) && !strcmp(m.did, "FADT B2=BE "));
    /* CF9h of the FADT, with the value of the FADT. */
    CHECK(run(0xcf9, 6, 0, 0, 1) && !strcmp(m.did, "FADT CF9=6 "));
    /* The FADT's way does not work, or there is none. */
    CHECK(run(0xb2, 0xbe, 0xb2, 0, 1) && !strcmp(m.did, "FADT B2=BE CF9 CF9=6 "));
    CHECK(run(0, 0xbe, 0, 0, 1) && !strcmp(m.did, "CF9 CF9=6 "));
    /* Nothing works: the function comes back, after each wait once, and GIF is 0. */
    CHECK(!run(0xb2, 0xbe, 0, 0, 0) && !strcmp(m.did, "FADT B2=BE CF9 CF9=6 ") && !m.gif);
    CHECK(m.now >= 10 * Hz && m.now < 11 * Hz);
    CHECK(!run(0xcf9, 0xe, 0, 0, 0) && !strcmp(m.did, "FADT CF9=E ") && !m.gif);
    CHECK(m.now >= 5 * Hz && m.now < 6 * Hz);
    /* Without a voice: the same ports in the same order, each with GIF = 1. */
    voice = 0;
    CHECK(run(0xb2, 0xbe, 0xb2, 1, 0) && !strcmp(m.did, "B2=BE "));
    CHECK(run(0xb2, 0xbe, 0xb2, 0, 1) && !strcmp(m.did, "B2=BE CF9=6 "));
    CHECK(!run(0, 0xbe, 0, 0, 0) && !strcmp(m.did, "CF9=6 ") && !m.gif);
    /* A wait without a write: GIF is 1 for all of it but the reading that sets its end. */
    memset(&m, 0, sizeof m);
    ip_reset_wait(&second, 60 * IP_CLOCK_UNITS_PER_SECOND, 0, 0xbe);
    CHECK(!m.did[0] && !m.gif && m.closed == 1 && m.now >= 60 * (uint64_t)Hz && m.now < 61 * (uint64_t)Hz);
    puts("ip_reset_test: PASS");
    return 0;
}
