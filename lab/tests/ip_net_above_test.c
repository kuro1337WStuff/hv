/** @file Host test of firmware/ip_net_above.h: bridges that are closed or lie, and L0s at the port above the card,
 * which is changed alone and only where it was on.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_net_above_test.c, run without arguments. */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_net_above.h"

static int failed;
#define CHECK(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); failed = 1; } } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

/* ---- the machine: 00:15.0 leads to bus 1, 01:00.0 to bus 3, and there is the card ---- */
enum { Far, Near, Card, Functions, CardAt = 3 << 16 };
static struct { uint32_t at, reg[64]; } function[Functions];
static unsigned writes;
static int sticky; /* the port keeps its Link Control */
static uint32_t *place(uint32_t address)
{
    for (unsigned i = 0; i < Functions; ++i)
        if (function[i].at == (address & 0xffff00)) return &function[i].reg[address >> 2 & 63];
    return 0;
}
static uint32_t pci_read(void *ctx, uint32_t address)
{
    CHECK(ctx == &writes && !(address & 3));
    const uint32_t *p = place(address);
    return p ? *p : ~0u;
}
static void pci_write(void *ctx, uint32_t address, uint32_t value)
{
    uint32_t *p = place(address);
    CHECK(ctx == &writes && p == &function[Near].reg[0x50 / 4] && !(address & 3) && !(value >> 16));
    ++writes;
    if (p && !sticky) *p = (*p & 0xffff0000) | value;
}
/* ip_pci_hide.h has functions that need them; none of those is called here. */
uint32_t ip_mmcfg_read(uint64_t at) { (void)at; CHECK(!"configuration space by memory"); return 0; }

static IpNetList list;
static void anew(uint32_t type, uint32_t control)
{
    static const uint32_t at[Functions] = {0x15 << 11, 1 << 16, CardAt}, buses[Functions] = {0x030100, 0x030301, 0};
    memset(function, 0, sizeof function);
    memset(&list, 0, sizeof list);
    writes = 0;
    sticky = 0;
    for (unsigned i = 0; i < Functions; ++i) {
        IpLookFunction f;
        memset(&f, 0, sizeof f);
        function[i].at = f.at = at[i];
        function[i].reg[1] = 0x00100007;
        f.reg[2] = i == Card ? 0x02000000 : 0x06040000;
        f.reg[3] = i == Card ? 0 : 1 << 16;
        f.reg[6] = buses[i];
        function[i].reg[0x34 / 4] = 0x40;
        function[i].reg[0x40 / 4] = 0x00000010 | type << 20;
        function[i].reg[0x50 / 4] = 0xb0110000 | control; /* the upper half is Link Status, which has to stay */
        ip_net_note(&list, &f);
    }
}
static IpNetAbove above;
static const char *look(uint32_t at)
{
    memset(&above, 0xa5, sizeof above);
    return ip_net_above(&list, at, pci_read, &writes, &above);
}
static const char *l0s(uint32_t on) { return ip_net_l0s(pci_read, pci_write, &writes, &above, on); }

static void check_way(void)
{
    anew(4, 0);
    CHECK(!look(CardAt) && above.bridges == 2 && above.at[0] == 1 << 16 && above.at[1] == 0x15 << 11);
    CHECK(above.command[0] == 7 && above.command[1] == 7);
    for (unsigned bridge = Far; bridge <= Near; ++bridge) for (uint32_t command = 0; command < 8; ++command) {
        anew(4, 0);
        function[bridge].reg[1] = 0x00100000 | command;
        CHECK((command & 6) == 6 ? !look(CardAt) : is(look(CardAt), "NET BRIDGE"));
        CHECK(above.bridges == 2 && above.command[bridge == Far] == command); /* for the log */
    }
    anew(4, 1);
    CHECK(!look(5 << 11) && !above.bridges && !above.link && !above.l0s); /* on a root bus */
    CHECK(!l0s(0) && !l0s(1) && !writes);
    list.lost = 1;
    CHECK(is(look(CardAt), "NET BRIDGE") && !above.bridges);
}
static void check_l0s(void)
{
    for (uint32_t control = 0; control < 4; ++control) {
        anew(control & 2 ? 4 : 6, 0x40 | control);
        CHECK(!look(CardAt) && above.link == (1 << 16 | 0x50) && above.l0s == (control & 1));
        CHECK(!l0s(0));
        CHECK(function[Near].reg[0x50 / 4] == (0xb0110040 | (control & 2))); /* L1 stays */
        CHECK(!l0s(1));
        CHECK(function[Near].reg[0x50 / 4] == (0xb0110040 | control));
        CHECK(writes == (control & 1 ? 2u : 0u));
    }
    /* What somebody else has changed in between stays. */
    anew(4, 0x43);
    CHECK(!look(CardAt) && !l0s(0));
    function[Near].reg[0x50 / 4] ^= 0x60;
    CHECK(!l0s(1) && function[Near].reg[0x50 / 4] == 0xb0110023);
    anew(4, 1);
    sticky = 1;
    CHECK(!look(CardAt) && is(l0s(0), "NET L0S"));
    /* In a bridge to PCI, an endpoint or the upper port of a switch it would be another link. */
    static const uint32_t others[] = {0, 1, 5, 7, 8};
    for (unsigned i = 0; i < sizeof others / sizeof *others; ++i) {
        anew(others[i], 1);
        CHECK(!look(CardAt) && !above.link && !l0s(0) && !l0s(1) && !writes);
    }
    anew(4, 1);
    function[Near].reg[1] = 7; /* it has no list of capabilities */
    CHECK(!look(CardAt) && !above.link && !l0s(0) && !writes);
}

int main(void)
{
    check_way();
    check_l0s();
    if (!failed) puts("ip_net_above_test: ok");
    return failed;
}
