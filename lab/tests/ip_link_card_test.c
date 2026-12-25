/** @file Host test of firmware/ip_link_card.h: another chip, a BAR that the driver does not know, and each page of the
 * chip with each memory type that is not UC.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_link_card_test.c, run without arguments. */
#define HV_NPT_HOST_TYPES
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int failed;
#define CHECK(what) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, #what); failed = 1; } } while (0)

/* ---- what ip_loader.c has in front of the header ---- */
static char said[1024];
static void ip_out(const char *text) { strcat_s(said, sizeof said, text); }
static void ip_field(const char *name, uint64_t value)
{
    char digits[24];
    sprintf_s(digits, sizeof digits, "%llX", (unsigned long long)value);
    ip_out(name); ip_out(digits);
}
#include "../../firmware/ip_link_card.h"

#define CONFIG UINT64_C(0xe0300000)
#define BAR UINT64_C(0xfea20000)
static uint32_t id, bar;
uint32_t ip_mmcfg_read(uint64_t at) { return at == CONFIG ? id : at == CONFIG + 0x10 ? bar : ~0u; }
void ip_mmcfg_write16(uint64_t at, uint32_t value) { (void)at; (void)value; CHECK(!"it only asks"); }

static StockMtrr mtrr;
static uint64_t registers;
static void anew(void)
{
    memset(&mtrr, 0, sizeof mtrr);
    mtrr.enabled = 1;
    mtrr.phys_bits = 40;
    mtrr.default_type = StockMtrrUc;
    id = 0x10d38086;
    bar = (uint32_t)BAR;
}
/** One page gets a type of its own. */
static void page(uint64_t at, uint8_t type)
{
    mtrr.count = 1;
    mtrr.base[0] = at | type;
    mtrr.mask[0] = ((UINT64_C(1) << 40) - 0x1000) | 0x800;
}
static const char *ask(void) { said[0] = 0; registers = 1; return link_card_ask(&mtrr, CONFIG, &registers); }
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

int main(void)
{
    static const uint8_t types[] = {StockMtrrWc, StockMtrrWt, StockMtrrWp, StockMtrrWb};
    anew();
    CHECK(!ask() && registers == BAR && !strcmp(said, "HV:IP:PACKETS:CARD=10D38086:REGISTERS=FEA20000\r\n"));

    anew(); id = 0x100f8086;
    CHECK(is(ask(), "NET CARD") && !registers);
    anew(); id = ~0u;
    CHECK(is(ask(), "NET CARD") && !registers);
    static const uint32_t bars[] = {0, 0xfea20004, 0xfea20008, 0x4001}; /* none, 64 bits, prefetchable, I/O ports */
    for (unsigned i = 0; i < sizeof bars / sizeof *bars; ++i) {
        anew(); bar = bars[i];
        CHECK(is(ask(), "NET BAR") && !registers);
    }

    for (unsigned t = 0; t < sizeof types; ++t) {
        for (uint64_t at = 0; at < IpNetRegisters; at += 0x1000) {
            anew(); page(BAR + at, types[t]);
            CHECK(is(ask(), "NET NOT UNCACHED"));
        }
        anew(); page(CONFIG, types[t]);
        CHECK(is(ask(), "NET NOT UNCACHED") && strstr(said, "HV:IP:PACKETS:PAGE=E0300000:MTRR="));
        /* The neighbours are not the driver's. */
        anew(); page(BAR + IpNetRegisters, types[t]); CHECK(!ask());
        anew(); page(BAR - 0x1000, types[t]); CHECK(!ask());
        anew(); page(CONFIG + 0x1000, types[t]); CHECK(!ask());
    }
    anew(); mtrr.default_type = StockMtrrWb;
    CHECK(is(ask(), "NET NOT UNCACHED"));
    mtrr.enabled = 0; /* then all is UC (APM p. 694) */
    CHECK(!ask());

    if (!failed) puts("ip_link_card: good");
    return failed;
}
