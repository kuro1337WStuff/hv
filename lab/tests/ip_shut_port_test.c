/** @file Host test of what HV_IP_LINK adds to firmware/ip_pci_hide.h: a guest's accesses to the closed
 * functions and to the visible bridges, by port and by memory. The machine here has bytes for its
 * registers, and a write is judged by what it would have changed in them.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_shut_port_test.c, run without arguments. */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#define HV_INPLACE 1 /* the image that has it, as build.cmd names it */
#define HV_BUILD_DEBUG 0
#define HV_WIRE 0
#define HV_IP_HIDE_CLASS 0x0c03
#define HV_IP_LINK 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static uint32_t port_in(uint16_t port, unsigned bytes);
static void port_out(uint16_t port, unsigned bytes, uint32_t value);
#define IP_PCI_IN(port, bytes) port_in(port, bytes)
#define IP_PCI_OUT(port, bytes, value) port_out(port, bytes, value)
#define IP_MSR_READ(msr, value) (*(value) = 0, (msr) != 0xc0010015u)
#define IP_MSR_WRITE(msr, value) (abort(), (void)(msr), (void)(value), 1) /* nothing here writes one */
#include "../../firmware/ip_pci_hide.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); if (++failures > 20) exit(1); } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }
#define PLACE(bus, device, function) ((uint32_t)(bus) << 8 | (uint32_t)(device) << 3 | (uint32_t)(function))
#define BASE UINT64_C(0xe0000000)

/* ---- the machine ---- */
enum { Device, Closed, Beside, Visible, Places };
static const uint32_t place[Places] = {PLACE(11, 0, 0), PLACE(0, 0x16, 1), PLACE(0, 0x16, 0), PLACE(0, 0x11, 0)};
static uint8_t space[Places][0x1000];
static uint8_t outside[8]; /* CF8h to CFBh and D00h to D03h */
static uint32_t address;
static int wide;           /* the machine takes bits 27:24 of CF8h as more of the register number */
static unsigned writes;
static IpPciHide h;

static uint8_t *port_byte(uint32_t port)
{
    static uint8_t nobody;
    if (port < 0xcfc) return &outside[port - 0xcf8];
    if (port >= 0xd00) return &outside[4 + port - 0xd00];
    for (unsigned i = 0; i < Places; ++i)
        if (address >> 31 && (address >> 8 & 0xffff) == place[i])
            return &space[i][(address & 0xfc) + (wide ? address >> 16 & 0xf00 : 0) + port - 0xcfc];
    nobody = 0xff;
    return &nobody;
}
static uint32_t port_in(uint16_t port, unsigned bytes)
{
    uint32_t value = 0;
    if (port == 0xcf8 && bytes == 4) return address;
    for (unsigned i = 0; i < bytes; ++i) value |= (uint32_t)*port_byte(port + i) << 8 * i;
    return value;
}
static void port_out(uint16_t port, unsigned bytes, uint32_t value)
{
    if (port == 0xcf8 && bytes == 4) { address = value; return; }
    ++writes;
    for (unsigned i = 0; i < bytes; ++i) *port_byte(port + i) = (uint8_t)(value >> 8 * i);
}
uint32_t ip_mmcfg_read(uint64_t at)
{
    uint32_t value = 0xffffffff;
    CHECK(h.lock); /* else CF8h might say something else by now */
    for (unsigned i = 0; i < Places; ++i)
        if ((at - BASE) >> 12 == place[i]) memcpy(&value, &space[i][at & 0xffc], 4);
    return value;
}
static void machine(void)
{
    for (unsigned i = 0; i < Places; ++i)
        for (unsigned n = 0; n < 0x1000; ++n) space[i][n] = (uint8_t)(n * 7 + (n >> 8) * 13 + i * 31 + 1);
    memset(outside, 0x5a, sizeof outside);
    memset(&h, 0, sizeof h);
    h.memory = BASE;
    h.devices = 1;
    h.device[0] = (uint16_t)place[Device];
    h.shut.places = 2;
    h.shut.place[0].at = (uint16_t)place[Device];
    h.shut.place[0].functions = 0xff;
    h.shut.place[1].at = PLACE(0, 0x16, 0);
    h.shut.place[1].functions = 2;
    h.shut.bridges = 1;
    h.shut.bridge[0] = (uint16_t)place[Visible];
    memcpy(&h.shut.buses[0], &space[Visible][0x18], 4);
}

/* ---- the guest ---- */
static uint32_t bridge; /* what the last access said about a visible bridge */
static const char *go(int in, uint32_t port, unsigned bytes, uint64_t *rax)
{
    int fault = 1;
    const uint64_t info = (uint64_t)port << 16 | 0x200 | bytes << 4 | (unsigned)in;
    writes = 0;
    CHECK(ip_pci_port_mine(&h, info));
    const char *why = ip_pci_port(&h, info, rax, &fault, &bridge);
    CHECK(!fault && !h.lock && !(bridge && (in || why))); /* only for a write that was made */
    return why;
}
static void check_hidden(void)
{
    machine();
    for (uint32_t at = 0; at < 0x10000; ++at) {
        const int want = (at & 0xfff8) == place[Device] || at == place[Closed];
        if (ip_pci_hidden(&h, at) != want || ip_pci_by_memory(&h, BASE + ((uint64_t)at << 12) + 0xffc) != want) CHECK(0);
    }
    for (unsigned i = 0; i < Places; ++i) {
        uint64_t rax = 0;
        address = 0x80000000u | place[i] << 8;
        CHECK(!go(1, 0xcfc, 4, &rax));
        CHECK(rax == (i <= Closed ? 0xffffffffu : *(uint32_t *)space[i]));
        rax = 0;
        CHECK(!go(0, 0xcfc, 4, &rax) && writes == (i > Closed ? 1u : 0u) && !!space[i][0] == (i <= Closed));
    }
}
/** Every register, port, width, and one changed byte or none, at the bridge and at the one beside. */
static void check_ports(void)
{
    static uint8_t before[0x1000];
    unsigned stops = 0, carried = 0;
    for (wide = 0; wide < 2; ++wide)
        for (uint32_t upper = 0; upper < 16; upper += 5)
            for (unsigned who = Beside; who <= Visible; ++who)
                for (uint32_t offset = 0; offset < 0x100; offset += 4)
                    for (unsigned bytes = 1; bytes <= 4; bytes *= 2)
                        for (uint32_t port = 0xcfd - bytes; port < 0xd00; ++port)
                            for (unsigned flip = 0; flip <= bytes; ++flip) {
                                int moved = 0, same = 1;
                                uint64_t rax = 0;
                                machine();
                                address = 0x80000000u | upper << 24 | place[who] << 8 | offset;
                                for (unsigned i = 0; i < bytes; ++i) {
                                    const uint32_t n = offset + port + i - 0xcfc;
                                    const int data = port + i >= 0xcfc && port + i < 0xd00, bus = data && n >= 0x18 && n < 0x1b;
                                    /* Behind a register number above FFh the byte itself may be another one. */
                                    const uint8_t old = bus ? space[who][n] : *port_byte(port + i);
                                    rax |= (uint64_t)(uint8_t)(old ^ (i == flip ? 0x40 : 0)) << 8 * i;
                                    if (bus && i == flip) moved = 1;
                                }
                                memcpy(before, space[who], sizeof before);
                                const char *why = go(0, port, bytes, &rax);
                                if (moved && who == Visible) {
                                    if (!is(why, "LINK BUSES MOVED") || writes) CHECK(0);
                                    ++stops;
                                } else {
                                    for (unsigned i = 0; i < bytes; ++i) same &= *port_byte(port + i) == (uint8_t)(rax >> 8 * i);
                                    if (why || writes != 1 || !same) CHECK(0);
                                    if (bridge != (who == Visible ? (address & ~3u) + port - 0xcfc : 0)) CHECK(0);
                                    ++carried;
                                }
                                if (writes == 0 && memcmp(before, space[who], sizeof before)) CHECK(0);
                            }
    CHECK(stops && carried > stops);
    wide = 0;

    /* A read is none, and without bit 31 CFCh is no register. */
    machine();
    uint64_t rax = 0;
    address = 0x80000018u | place[Visible] << 8;
    CHECK(!go(1, 0xcfc, 4, &rax) && rax == *(uint32_t *)&space[Visible][0x18]);
    address &= 0x7fffffff;
    rax = 0;
    CHECK(!go(0, 0xcfc, 4, &rax) && writes == 1 && !bridge);
}

/** The visible bridge was reset, and the guest gives it its numbers back by CFCh, in one write or byte
 * by byte. */
static void check_reset(void)
{
    for (unsigned bytes = 1; bytes <= 4; bytes *= 2) {
        machine();
        const uint32_t first = h.shut.buses[0];
        memset(&space[Visible][0x18], 0, 3);
        address = 0x80000018u | place[Visible] << 8;
        uint64_t rax = 0;
        CHECK(!go(1, 0xcfc, 4, &rax) && !(rax & 0xffffff)); /* the guest sees that they are gone */
        rax = first ^ 0x0100;
        CHECK(is(go(0, 0xcfc, 4, &rax), "LINK BUSES MOVED") && !writes);
        for (unsigned at = 0; at < 4; at += bytes) {
            rax = first >> 8 * at;
            CHECK(!go(0, 0xcfc + at, bytes, &rax) && writes == 1);
        }
        CHECK(!memcmp(&space[Visible][0x18], &first, 4));
        rax = 0;
        CHECK(is(go(0, 0xcfc, 4, &rax), "LINK BUSES MOVED") && !writes); /* and not away again */
    }
}

static __declspec(align(4096)) uint8_t vmcb[4096];
static void put64(unsigned at, uint64_t v) { memcpy(vmcb + at, &v, 8); }
static void check_stores(void)
{
    static const struct { uint8_t bytes, length, insn[4]; } form[] = {
        {1, 2, {0x88, 0x01}}, {2, 3, {0x66, 0x89, 0x01}}, {4, 2, {0x89, 0x01}}, {8, 3, {0x48, 0x89, 0x01}}};
    static IpBank bank;
    IpMovStore store;
    machine();
    memset(vmcb, 0, sizeof vmcb);
    vmcb[0x412] = 0x9b; vmcb[0x413] = 0x02; vmcb[0x4d1] = 0x15; /* 64-bit code */
    put64(0x078, UINT64_C(0x100000007)); put64(0x578, 0x1000);
    const uint8_t *own = space[Visible];
    const uint32_t buses = *(const uint32_t *)&own[0x18];
    for (unsigned f = 0; f < 4; ++f)
        for (uint32_t offset = 0; offset < 0x1000; ++offset)
            for (unsigned flip = 0; flip <= form[f].bytes; ++flip) {
                uint64_t value = UINT64_C(0xa5a5a5a5a5a5a5a5);
                int moved = 0;
                for (unsigned i = 0; i < form[f].bytes; ++i) {
                    const uint8_t old = offset + i < 0x1000 ? own[offset + i] : 0;
                    value = (value & ~(UINT64_C(0xff) << 8 * i)) | (uint64_t)(uint8_t)(old ^ (i == flip ? 1 : 0)) << 8 * i;
                    if (i == flip && offset + i >= 0x18 && offset + i < 0x1b) moved = 1;
                }
                const uint64_t where = BASE + ((uint64_t)place[Visible] << 12) + offset;
                vmcb[0xd0] = 15; memcpy(vmcb + 0xd1, form[f].insn, 4);
                put64(0x5f8, value); put64(0x080, where);
                const char *why = ip_pci_bridge_store(vmcb, &bank, buses, buses, &store);
                const int fits = (offset & 3) + form[f].bytes <= 4;
                if (!fits ? !is(why, "PCI STORE FORM") : moved ? !is(why, "LINK BUSES MOVED") : why != 0) CHECK(0);
                if (!why && (store.where != where || store.bytes != form[f].bytes || store.next != 0x1000u + form[f].length ||
                             memcmp(&store.value, &value, form[f].bytes))) CHECK(0);
                why = ip_pci_bridge_store(vmcb, &bank, 0, buses, &store); /* the same behind a reset */
                if (!fits ? !is(why, "PCI STORE FORM") : moved ? !is(why, "LINK BUSES MOVED") : why != 0) CHECK(0);
            }
    put64(0x080, BASE + ((uint64_t)place[Visible] << 12) + 0x3c);
    memcpy(vmcb + 0xd1, "\x09\x01\x90", 3); CHECK(is(ip_pci_bridge_store(vmcb, &bank, buses, buses, &store), "PCI STORE FORM"));
    vmcb[0xd0] = 0; CHECK(is(ip_pci_bridge_store(vmcb, &bank, buses, buses, &store), "PCI STORE BYTES"));
    put64(0x078, UINT64_C(0x100000005)); CHECK(is(ip_pci_bridge_store(vmcb, &bank, buses, buses, &store), "PCI FAULT KIND"));
}

int main(void)
{
    check_hidden();
    check_ports();
    check_reset();
    check_stores();
    if (failures) return 1;
    puts("ip_shut_port: PASS");
    return 0;
}
