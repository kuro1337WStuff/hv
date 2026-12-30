/** @file Host test of the image that has an IOMMU and a network port of its own: IpHostStart() and IpExit() run here as they
 * are, with the model of the unit (ip_iommu_model.h), a chip whose every transfer goes through that unit, and a PC.
 *   The unit translates, with nothing left of what it has read before, when the driver touches the chip for the first time
 *   and when the key is made. If it does not start, nobody touches the chip and there is no key.
 *   While the guest runs, a blocked access of the port stops the machine by name at an exit, and one of another device is a
 *   line and no stop. Processor 0 also looks for orders behind its exits (ip_serial.h): each of the two looks keeps its time,
 *   and in an open session both do their work behind the same exit.
 * And each negative (HV_IP_IOMMU in hv_config.h) ends as it is declared, here at least:
 *   4 the PC is found; 9 rings-shut and 11 port-common: LINK NO PC, with a record of the port and without one;
 *   6 the fixture: ip_iommu_shots.h finds two records, and the link goes on; 10 rings-open: likewise, but another device
 *   reaches the last page of the rings; 8 port-wide: no record, and the PC gets what stands on the target page.
 * What the maps hold is tested in ip_iommu_map_test.c, and the reading of the log in ip_iommu_take_test.c. That a real chip,
 * or VMware's, does the same behind a blocked access is not shown here: the chip below can do it in several ways.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_iommu_port_test.c, and with /DHV_IP_IOMMU=6, 8, 9, 10 and 11 */
#include <intrin.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t UINT8, BOOLEAN;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
#define TRUE 1
#define FALSE 0
#define HV_INPLACE 1
#define HV_FAULT_IP 0
#define HV_WIRE 0
#ifndef HV_IP_IOMMU
#define HV_IP_IOMMU 4
#endif
#if HV_IP_IOMMU == 4 || HV_IP_IOMMU == 11
#define HV_IP_PORT_ID 0x10d38086
#define HV_IP_LINK 1
#else
#define HV_IP_HIDE_CLASS 0x0200
#define HV_IP_LINK 2
#endif
#define HV_IP_PACKETS 1
#define HV_BUILD_DEBUG 0
#define HV_CFG_OPT 1
#pragma warning(disable : 4100 4505 4701 4702) /* what the steps below leave unused of the hypervisor */
__declspec(dllimport) void *__stdcall VirtualAlloc(void *at, size_t bytes, unsigned long type, unsigned long protect);

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

/* ---- the processor ---- */
static jmp_buf stopped;
static uint64_t gdt_of(void);
static void made_gdtr(void *to) { const uint64_t at = gdt_of(); memcpy((uint8_t *)to + 2, &at, 8); }
static uint64_t made_dr[8];
static uint64_t tsc(void), made_tsc(void);
static uint64_t made_msr(uint32_t msr)
{
    return msr == 0xc0010114u ? 2 : msr == 0xc0000080u ? 0x1d01 : msr == 0x277 ? UINT64_C(0x0007040600070406) : 0;
}
#define __rdtsc() made_tsc()
#define IP_CLOCK_TSC() made_tsc()
#define _sgdt(to) made_gdtr(to)
#define __readmsr(msr) made_msr(msr)
#define __writemsr(msr, value) ((void)(msr), (void)(value))
#define __writecr0(value) ((void)(value))
#define __readcr0() UINT64_C(0x80010011)
#define __readcr3() UINT64_C(0)
#define __readcr4() UINT64_C(0x660)
#define __invlpg(at) ((void)(at))
#define __wbinvd() ((void)0)
#define __halt() longjmp(stopped, 1)
#define __ud2() longjmp(stopped, 1)
#define _disable() ((void)0)
#define __readdr(n) made_dr[n]
#define __writedr(n, value) ((void)(made_dr[n] = (value)))
#define __svm_stgi() longjmp(stopped, 1) /* only the end of a stop does this here, in front of its minute */
#define __svm_clgi() ((void)0)
#define __lidt(from) ((void)(from))
#define IP_LOG_IN(port) ((uint8_t)0x60)
#define IP_LOG_OUT(port, value) ((void)(value))

/* ---- the two devices ---- */
static uint64_t unit_read(uint32_t at);
static void unit_write(uint32_t at, uint64_t value);
#define IP_IOMMU_READ(u, at) ((void)(u), unit_read(at))
#define IP_IOMMU_WRITE(u, at, value) ((void)(u), unit_write(at, value))
static uint32_t chip_read(uint32_t at), pci_read(uint32_t at);
static void chip_write(uint32_t at, uint32_t value), pci_write16(uint32_t at, uint32_t value);
#define IP_NET_READ(n, at) ((void)(n), chip_read(at))
#define IP_NET_WRITE(n, at, value) ((void)(n), chip_write(at, value))
#define IP_NET_PCI_READ(config, at) ((void)(config), pci_read(at))
#define IP_NET_PCI_WRITE16(config, at, value) ((void)(config), pci_write16(at, value))
static int made_random(unsigned __int64 *value);
#define IP_RANDOM_CPUID(regs, leaf) ((void)(leaf), (regs)[0] = 7, (regs)[1] = 1 << 18)
#define IP_RANDOM_STEP(value) made_random(value)
#include "../../firmware/hv_config.h"
#include "../../firmware/ip_host.h"

static uint64_t gdt_of(void) { return (uint64_t)ip_cpu_at(ip_hv, 0)->gdt; }
void ip_window(void) {}
uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d) { return 0; }
void ip_end_gate(void) {}
void ip_end_sx_gate(void) {}
uint32_t ip_mmcfg_read(uint64_t at) { return 0; }
void ip_mmcfg_write8(uint64_t at, uint32_t value) {}
void ip_mmcfg_write16(uint64_t at, uint32_t value) {}
void ip_mmcfg_write32(uint64_t at, uint32_t value) {}
int ip_msr_read(uint32_t msr, uint64_t *value) { *value = 0; return 0; }
int ip_msr_write(uint32_t msr, uint64_t value) { return 0; }

static const uint64_t *unit_page(uint64_t at) { return ip_unit_page(&ip_hv->unit, at); }
#define UNIT_BUFFERS ((IpIommuBuffers *)ip_hv->unit.demand.buffers)
#define UNIT_BUFFERS_AT ip_hv->unit.demand.buffers
#include "ip_iommu_model.h"

enum { Port = 0x0300, Other = 0x0018, Tables = 64, RegionBytes = 0x4000000, LastPage = 0x10000 /* of the rings */ };
#define REGION UINT64_C(0x103e000000) /* below 1 TiB, for the unit of the bench puts out 40 bits */
#define BAR 0xfe600000u

static unsigned touches, keys, masters; /* of the chip; words of the key; transfers switched on */
static const char *early;               /* the first of them that came while the unit did not protect */
static uint64_t rings_at(void) { return (uint64_t)IP_NET_RINGS(ip_hv); }
/** Where the guest and all other devices come out that ask for an address in the block. */
static uint64_t spare_of(uint64_t at) { return at + ip_hv->unit.demand.hidden[0].bytes; }
/** The unit has to be on, with nothing stale, and the port has its rings and not what lies in front of them; in two of the
 * negatives it has what those are about. */
static void protects(const char *what)
{
    const uint64_t rings = rings_at();
    const UnitGo its = go(Port, rings), out = go(Port, rings - 8);
#if HV_IP_IOMMU == 11
    const int right = its.how == UnitPasses && its.to == spare_of(rings) && out.how == UnitPasses && out.to == spare_of(rings - 8);
#elif HV_IP_IOMMU == 9
    const int right = its.how == UnitFaults && out.how == UnitFaults;
#else
    const int right = its.how == UnitPasses && its.to == rings && out.how == UnitFaults;
#endif
    if ((!(unit.control & 1) || unit.stale_devices || unit.stale_domains || !right) && !early) early = what;
}
static int made_random(unsigned __int64 *value)
{
    protects("the key");
    *value = UINT64_C(0x9e3779b97f4a7c15) * ++keys;
    return 1;
}

/* ---- the chip: it does at once what it is told (the pages are in ip_net_82574.h) ---- */
static uint32_t registers[IpNetRegisters / 4], config[64];
static uint64_t held[IpNetPlaces]; /* the buffers of the receive descriptors that it has fetched */
static struct {
    int eager;     /* it fetches receive descriptors when the tail is written, and does not look at them again */
    int tells;     /* behind a blocked access it says that it is done, and goes on; else it hangs until a reset */
    int jams;      /* a blocked request stays open: 1 until the reset, 2 for good */
    unsigned wild; /* with the frame of this number, from 1 on, it also reads where it was never sent */
    unsigned domain; /* the records of its faults have this DomainID, and not that of its map; 0: they have that one */
} chip;
static int stuck, jammed;
static unsigned frames; /* that it was told to send */
static void pc_gets(const uint8_t *frame, uint32_t bytes);

/** One transfer of the chip. A unit that is off lets it pass as it is (p. 49), and the test goes on to say who was early.
 * @return the memory, NULL if the unit has blocked it. */
static uint8_t *dma(uint64_t at, int write)
{
    CHECK(config[1] & 4 && unit.control & 1);
    UnitGo g = {UnitPasses, at};
    if (unit.control & 1) g = unit_go(unit.table, ip_iommu_levels(unit.features), (int)(unit.features2 >> 11 & 1), Port, at, write);
    if (g.how == UnitPasses) {
        CHECK(g.to >= REGION && g.to < REGION + RegionBytes);
        return (uint8_t *)g.to;
    }
    const uint64_t *entry = unit_page((unit.table & UINT64_C(0x000ffffffffff000)) + Port * 32 / 4096 * 4096) + Port * 32 % 4096 / 8;
    const uint64_t domain = chip.domain ? chip.domain : entry[1] & 0xffff;
    unit_event(UINT64_C(2) << 60 | (uint64_t)write << 53 | domain << 32 | Port, at); /* pp. 153, 154 */
    jammed = chip.jams;
    return 0;
}
static uint64_t ring_of(uint32_t low, uint32_t high) { return (uint64_t)registers[high / 4] << 32 | registers[low / 4]; }
static void chip_done(uint64_t place, uint64_t rest)
{
    IpNetPlace *d = (IpNetPlace *)dma(place, 1);
    if (d) d->rest = rest | IP_NET_DONE;
}
static void chip_sends(void)
{
    uint32_t *head = &registers[IpNetTdh / 4];
    while (!stuck && registers[IpNetTctl / 4] & 2 && *head != registers[IpNetTdt / 4]) {
        const uint64_t place = ring_of(IpNetTdbal, IpNetTdbah) + *head * sizeof(IpNetPlace);
        const IpNetPlace *d = (const IpNetPlace *)dma(place, 0);
        if (!d) { stuck = 1; return; }
        const uint64_t at = d->at, rest = d->rest;
        if (++frames == chip.wild) (void)dma(0x6000, 0);
        const uint8_t *from = at ? dma(at, 0) : 0; /* a null descriptor moves no data */
        if (at && !from && !chip.tells) { stuck = 1; return; }
        chip_done(place, rest);
        *head = (*head + 1) % IpNetPlaces;
        if (from) pc_gets(from, (uint32_t)(rest & 0xffff));
    }
}
static void chip_gets(const uint8_t *frame, uint32_t bytes)
{
    uint32_t *head = &registers[IpNetRdh / 4];
    if (stuck || !(registers[IpNetRctl / 4] & 2) || *head == registers[IpNetRdt / 4]) return;
    const uint64_t place = ring_of(IpNetRdbal, IpNetRdbah) + *head * sizeof(IpNetPlace);
    const IpNetPlace *d = (const IpNetPlace *)dma(place, 0);
    if (!d) { stuck = 1; return; }
    const uint64_t at = chip.eager ? held[*head] : d->at;
    uint8_t *to = at ? dma(at, 1) : 0;
    if (at && !to && !chip.tells) { stuck = 1; return; }
    if (to) memcpy(to, frame, bytes);
    chip_done(place, bytes | IP_NET_LAST);
    *head = (*head + 1) % IpNetPlaces;
}
static uint32_t chip_read(uint32_t at)
{
    ++touches;
    protects("a register of the chip");
    switch (at) {
    case IpNetStatus: return IpNetUp | (jammed ? IpNetMasters : 0);
    case IpNetEec: return IpNetNvmRead;
    case IpNetMdic: return 1u << 28;
    case IpNetIms: return 0;
    case IpNetRal: return 0x33221102;
    case IpNetRah: return 1u << 31 | 0x5544;
    default: return registers[at / 4];
    }
}
static void chip_write(uint32_t at, uint32_t value)
{
    ++touches;
    protects("a register of the chip");
    if (at == IpNetCtrl && value & IpNetReset) {
        memset(registers, 0, sizeof registers);
        value &= ~(uint32_t)IpNetReset;
        stuck = 0;
        if (jammed == 1) jammed = 0;
    }
    registers[at / 4] = value;
    if (at == IpNetTdt || at == IpNetTctl) chip_sends();
    if (at == IpNetRdt && chip.eager)
        for (uint32_t i = registers[IpNetRdh / 4]; i != value; i = (i + 1) % IpNetPlaces) {
            const IpNetPlace *d = (const IpNetPlace *)dma(ring_of(IpNetRdbal, IpNetRdbah) + i * sizeof(IpNetPlace), 0);
            held[i] = d ? d->at : 0;
        }
}
static uint32_t pci_read(uint32_t at)
{
    ++touches;
    protects("the chip's configuration space");
    return config[at / 4];
}
static void pci_write16(uint32_t at, uint32_t value)
{
    ++touches;
    protects("the chip's configuration space");
    CHECK(at == 4);
    masters += value >> 2 & 1;
    config[1] = value;
}

/* ---- the PC at the other end ---- */
static const IpUdpCable cable = {{0}, {192, 168, 77, 1}, {192, 168, 77, 2}, 51000}, /* the address comes from the chip */
                        back = {{2, 0, 0, 0, 0, 2}, {192, 168, 77, 2}, {192, 168, 77, 1}, 50000};
static const IpUdpPeer hypervisor = {{0x02, 0x11, 0x22, 0x33, 0x44, 0x55}, 51000}, pc_at = {{2, 0, 0, 0, 0, 2}, 50000};
static struct {
    int there, orders;                   /* it answers the key; it sends an order each quarter of a second */
    int knows;                           /* the key */
    uint8_t key[IpHmacKey];
    uint64_t next;                       /* when the order goes out again */
    unsigned heard, answers, targets, wrong; /* frames; good answers; the datagram of the target page; anything else */
} pc;
static void pc_sends(unsigned kind, uint64_t number, uint64_t word, uint32_t words)
{
    static IpHmacWork work;
    uint8_t frame[IpUdpFrame] = {0}, *text = frame + IpUdpText;
    const uint32_t bytes = IpLinkHead + 8 * words;
    text[32] = IpLinkToHv;
    text[33] = (uint8_t)kind;
    text[36] = 1;
    text[38] = IpLinkVersion;
    memcpy(text + 40, &number, 8);
    if (words) memcpy(text + IpLinkHead, &word, 8);
    ip_hmac(&work, pc.key, text + IpHmacBytes, bytes - IpHmacBytes);
    memcpy(text, work.mac, IpHmacBytes);
    chip_gets(frame, ip_udp_send(&back, &hypervisor, frame, bytes));
}
/** The datagram that the hypervisor puts on the target page: 480 bytes of this text. */
static int is_target(const uint8_t *text, uint32_t count)
{
    if (count != 480) return 0;
    for (uint32_t i = 0; i < count; ++i) if (text[i] != (uint8_t)"HV TARGET PAGE "[i % 15]) return 0;
    return 1;
}
static void pc_gets(const uint8_t *frame, uint32_t bytes)
{
    static IpHmacWork work;
    const uint8_t *text;
    uint32_t count;
    IpUdpPeer from;
    if (!pc.there) return;
    ++pc.heard;
    if (ip_udp_take(&back, frame, bytes, &text, &count, &from) || from.port != hypervisor.port ||
        memcmp(from.mac, hypervisor.mac, 6)) { ++pc.wrong; return; }
    if (is_target(text, count)) { ++pc.targets; return; }
    if (count < IpLinkHead) { ++pc.wrong; return; }
    if (text[33] == IpLinkKey && count == IpLinkHead + IpHmacKey) {
        memcpy(pc.key, text + IpLinkHead, IpHmacKey);
        pc.knows = 1;
        pc.next = unit.now + Second / 4;
        pc_sends(IpLinkReady, 0, 0, 0);
        return;
    }
    ip_hmac(&work, pc.key, text + IpHmacBytes, count - IpHmacBytes);
    if (!ip_hmac_same(work.mac, text)) ++pc.wrong;
    else pc.answers += text[33] == IpLinkAnswer;
}
static uint64_t made_tsc(void)
{
    if (masters) unit.now += 1000000; /* the waits for a PC, and for a frame: 1 ms for each reading */
    if (pc.knows && pc.orders && unit.now >= pc.next) {
        pc.next = unit.now + Second / 4;
        pc_sends(IpLinkOrder, 1, IpSerialState, 1);
    }
    return tsc();
}

/* ---- the machine ---- */
static void *pages(size_t bytes)
{
    void *at = _aligned_malloc(bytes, 0x1000);
    if (!at) { puts("failed: no memory"); exit(1); }
    return memset(at, 0, bytes);
}
/** One processor, a unit that is off, tables for it as the loader makes them for this image, a chip, and no PC. */
static void machine(void)
{
    static const IpIommuDemand none = {0};
    static IpHv *hv;
    static uint8_t *cpu;
    if (!hv) {
        hv = pages(IP_HV_BYTES);
        cpu = pages(IP_CPU_BYTES);
    }
    memset(hv, 0, IP_HV_BYTES);
    memset(cpu, 0, IP_CPU_BYTES);
    memset((void *)REGION, 0, IP_TRACK_BYTES);
    memset(&ip_log, 0, sizeof ip_log);
    memset(registers, 0, sizeof registers);
    memset(config, 0, sizeof config);
    memset(&chip, 0, sizeof chip);
    memset(made_dr, 0, sizeof made_dr);
    memset(&pc, 0, sizeof pc);
    config[0] = 0x10d38086;
    config[4] = BAR;
    touches = keys = masters = frames = 0;
    stuck = jammed = 0;
    early = 0;
    reset();
    ip_hv = hv;
    static uint8_t smp[0x1000], apic[0x1000];
    memset(smp, 0, sizeof smp);
    hv->first = (uint64_t)cpu;
    hv->smp = (IpSmpCpu *)smp;
    hv->apic = (uint64_t)apic;
    hv->track = (IpTrack *)REGION;
    hv->clock = clock;
    hv->cpus = 1;
    hv->page_shut = 1;
    hv->chip.registers = BAR;
    hv->packets.net.rings = IP_NET_RINGS(hv);
    hv->packets.cable = cable;
    hv->packets.link.peer = pc_at;
    IpCpu *c = ip_cpu_at(hv, 0);
    c->starts = IpStartsTold + 1;
    c->start.efer = made_msr(0xc0000080u);
    c->start.begun = 1;
    hv->smp[0].state = IpSmpGuest;
    ip_state_controls(c->vmcb, (uint64_t)hv->iopm, (uint64_t)hv->msrpm, 0x1000, 1, 0);
    ip_vmcb_put64(c->vmcb, 0x4d0, 0x1000); /* EFER.SVME */

    IpUnit *u = &hv->unit;
    IpIommuDemand *d = &u->demand;
    *d = none;
    u->at = REGION + IP_TRACK_BYTES;
    u->bytes = IpIommuDeviceBytes + IpIommuBufferBytes + 0x1000 + Tables * 0x1000;
    d->devices = u->at;
    d->buffers = u->at + IpIommuDeviceBytes;
    u->mark = d->buffers + IpIommuBufferBytes;
    d->features = unit.features;
    d->registers = 0xfec10000;
    d->links = d->musts = IP_IOMMU_COHERENT;
    d->misc = 0x142800;
    d->port = IP_NET_MAPPED(Port);
    d->rings.start = IP_NET_REACH(hv);
    d->rings.bytes = IP_NET_REACH_BYTES;
    d->hiddens = d->closeds = 1;
    d->hidden[0].start = REGION;
    d->hidden[0].bytes = u->at + u->bytes - REGION;
    d->hidden[0].shown = REGION + d->hidden[0].bytes;
    d->closed[0].start = 0x7e123000;
    d->closed[0].bytes = 0x1000;
    if (2 * d->hidden[0].bytes > RegionBytes) { puts("failed: the region is too small"); exit(1); }
    memset((void *)spare_of((uint64_t)IP_NET_RINGS(hv)), 0, IP_NET_BYTES);
    StockNptPool pool = {(UINT64 *)(u->mark + 0x1000), u->mark + 0x1000, Tables, 0};
    const char *why = ip_iommu_build(d, &pool, (uint64_t *)d->devices);
    if (!why) why = ip_iommu_check(d, ip_unit_page, u, &u->seen).why;
    if (why) { printf("failed: the tables: %s\n", why); exit(1); }
}
static int said(const char *line) { return strstr(ip_log.ring, line) != 0; }

/** The start of processor 0. @return 1: it has ended in a stop; 0: the guest is next. */
static int starts(void)
{
    if (setjmp(stopped)) return 1;
    (void)IpHostStart(&ip_cpu_at(ip_hv, 0)->start);
    return 0;
}
static void in_time(int line)
{
    if (early) { printf("FAIL: line %d: the unit does not protect yet, and somebody uses %s\n", line, early); ++failures; }
}
/** The one record that rings-shut has to leave: the chip fetches its first descriptor, in the rings themselves. */
static void rings_record(void)
{
    char line[160];
    sprintf_s(line, sizeof line, "HV:IP:IOMMU:EVENT=PAGE FAULT:DEVICE=0000000000000300:FIRST=2000000200000300:AT=%016llX\r\n",
              (unsigned long long)(rings_at() + offsetof(IpNetRings, out)));
    CHECK(HV_IP_IOMMU == 9 ? said(line) : !said("HV:IP:IOMMU:EVENT="));
}
static void the_start(void)
{
    machine();
    CHECK(starts() && said("HV:IP:IOMMU:ON=0000000000000001") && said("HV:IP:STOP=LINK NO PC\r\n"));
    CHECK(touches && keys == IpHmacKey / 8 && masters == 1 && !unit.broken && unit.control & 1);
    rings_record();
    in_time(__LINE__);

    machine();
    unit.still = 0x10; /* it never says that it takes commands */
    pc.there = pc.orders = 1;
    CHECK(starts() && said("HV:IP:STOP=IOMMU NOT RUNNING\r\n") && !touches && !keys && !pc.heard);
}

/** The guest runs so many ticks and exits with this code. @return 1: the machine has stopped. */
static int leaves_with(uint64_t ticks, uint64_t code)
{
    IpCpu *c = ip_cpu_at(ip_hv, 0);
    unit.now += ticks;
    ip_vmcb_put64(c->vmcb, 0x070, code);
    ip_vmcb_put64(c->vmcb, 0x0a8, 0);
    ip_vmcb_put64(c->vmcb, 0x578, 0x1000);
    ip_vmcb_put64(c->vmcb, 0x0c8, 0x1002); /* nRIP */
    if (setjmp(stopped)) return 1;
    (void)IpExit(&c->start);
    return 0;
}
/** With INVD (AMD APM vol. 2, 24593 Rev. 3.46, p. 1262), behind 20 ms: longer than two looks lie apart. */
static int leaves(void) { return leaves_with(20000000, 0x76); }
#if HV_IP_IOMMU != 11 /* where no port has a map of its own, none is told apart from the other devices */
/** The record of a page that is not present (48882 Rev. 3.11 p. 153). */
static void faults(uint32_t device, uint64_t domain, uint64_t at) { unit_event(UINT64_C(2) << 60 | domain << 32 | device, at); }
static void the_guest(void)
{
    machine(); /* the port asks for memory in the moment the unit goes on, though the loader has switched it off */
    unit.storm = 1;
    unit.storm_of = UINT64_C(2) << 60 | (uint64_t)IpIommuDomainPort << 32 | Port;
    pc.there = pc.orders = 1;
    CHECK(starts() && said("HV:IP:STOP=LINK PORT DMA\r\n") && !touches && !keys && !pc.heard);

    machine();
    CHECK(!ip_unit_start(&ip_hv->unit, &ip_hv->clock));
    CHECK(!leaves());
    faults(Other, IpIommuDomainAll, 0x5000);
    CHECK(!leaves() && said("HV:IP:IOMMU:EVENT=PAGE FAULT:DEVICE=0000000000000018"));
    CHECK(!leaves());

    /* Not in the middle of a line that the loader or the guest sends in pieces, but at the next exit. */
    IpCpu *c = ip_cpu_at(ip_hv, 0);
    unsigned site = 0;
    CHECK(!ip_debug_arm(&ip_hv->sites, 0x8000, 0, 0x4000, &site)); /* for the hit below: the next entry loads it */
    faults(Port, IpIommuDomainPort, 0x6000);
    c->used = 1;
    CHECK(!leaves());
    c->used = 0;
    c->sx = 1; /* nor behind an INIT. By hand: with one processor none is taken */
    CHECK(!leaves());
    c->sx = 0;
    c->index = 1; /* nor on another processor */
    CHECK(!leaves());
    c->index = 0;
    /* Nor at the hit of a hidden breakpoint, here one whose address another process has reached. */
    CHECK(c->debug.slot[site]);
    ip_vmcb_put64(c->vmcb, 0x568, IP_DR6_NONE | (UINT64_C(1) << c->debug.slot[site] >> 1));
    ip_vmcb_put64(c->vmcb, 0x550, 0x9000);
    CHECK(!leaves_with(20000000, 0x41) && c->debug.counts[site].foreign == 1);
    CHECK(leaves() && said("HV:IP:IOMMU:EVENT=PAGE FAULT:DEVICE=0000000000000300") && said("HV:IP:STOP=LINK PORT DMA\r\n"));
    CHECK(!unit.broken && !touches);
}
/** Exits 0.1 ms apart, and in front of each another device has asked for an address that it may not have. Neither look of
 * processor 0 keeps the other from its time: the port for orders has one in 1 ms (IP_SERIAL_LOOK), the log one in 10 ms. */
static void the_looks(void)
{
    enum { Ms = Second / 1000 };
    machine();
    CHECK(!ip_unit_start(&ip_hv->unit, &ip_hv->clock));
    const uint64_t begin = unit.now, before = ip_hv->heard.looks;
    unsigned stops = 0, lines = 0;
    for (unsigned i = 0; i < 1000; ++i) {
        faults(Other, IpIommuDomainAll, 0x5000);
        stops += leaves_with(Ms / 10, 0x76);
    }
    const uint64_t ms = (unit.now - begin) / Ms, orders = ip_hv->heard.looks - before, records = ip_hv->unit.others;
    CHECK(!stops && !unit.broken && ms >= 100 && ms < 200);
    CHECK(orders <= ms + 1 && orders >= ms * 3 / 4);
    CHECK(records <= (ms / 10 + 1) * IpUnitCalls && records >= ms / 10 * IpUnitCalls * 3 / 4);
    for (const char *at = ip_log.ring; (at = strstr(at, "HV:IP:IOMMU:EVENT=")) != 0; ++at) ++lines;
    CHECK(records >= 128 && records < 256 && lines == 32 + 2); /* the first 32, the 64th and the 128th */
}
#endif

/* ---- with a PC ---- */
#if HV_IP_IOMMU == 9 || HV_IP_IOMMU == 11
/** Neither may find the PC that is there, or its LINK NO PC would say nothing about the map. */
static void the_link(void)
{
    machine();
    pc.there = pc.orders = 1;
    CHECK(starts() && said("HV:IP:STOP=LINK NO PC\r\n") && !pc.heard && !said("HV:IP:IOMMU:SHOT="));
    rings_record();
    in_time(__LINE__);
}
#else
/** The guest runs, the order of the PC is answered, and nothing stops. */
static void goes_on(int line)
{
    unsigned rounds = 0;
    while (rounds < 100 && !pc.answers && !leaves()) ++rounds;
    if (!pc.answers || leaves() || pc.wrong || unit.broken || ip_hv->unit.port_faults) {
        printf("FAIL: line %d: the link does not go on: %u answers, %u wrong, %s\n", line, pc.answers, pc.wrong,
               unit.broken ? unit.broken : "the unit is well");
        ++failures;
    }
    in_time(line);
}
#if !HV_UNIT_SHOTS
static void the_link(void)
{
    machine();
    pc.there = pc.orders = 1;
    CHECK(!starts() && masters == 1 && frames == 1);
    CHECK(!said("HV:IP:IOMMU:SHOT=") && !said("HV:IP:IOMMU:EVENT="));
    goes_on(__LINE__);
}
/** Is a session open, and has the PC all text of the log? */
static int in_session(void) { return ip_hv->line.session.open && ip_hv->line.session.on; }
static int log_is_out(void) { return (uint32_t)ip_hv->packets.link.log == ip_log.written; }
/** The PC has begun a session. The look at the port for orders and the look at the unit's log both do their work behind one
 * exit: the order has its answer, and the record its line, which the PC gets at the next exit. A record of the port stops
 * the machine in a session too. */
static void the_session(void)
{
    machine();
    pc.there = 1;
    CHECK(!starts() && pc.knows);
    pc_sends(IpLinkOrder, 1, IpSerialHello, 1);
    CHECK(!leaves() && in_session() && pc.answers == 1);
    CHECK(!leaves() && log_is_out());

    faults(Other, IpIommuDomainAll, 0x5000);
    pc_sends(IpLinkOrder, 2, IpSerialState, 1);
    CHECK(!leaves() && in_session() && pc.answers == 2);
    CHECK(said("HV:IP:IOMMU:EVENT=PAGE FAULT:DEVICE=0000000000000018") && ip_hv->unit.others == 1 && !log_is_out());
    CHECK(!leaves() && in_session() && log_is_out());

    faults(Port, IpIommuDomainPort, 0x6000);
    CHECK(leaves() && in_session() && said("HV:IP:STOP=LINK PORT DMA\r\n") && !pc.wrong && !unit.broken);
}
#else
static uint64_t target_at(void) { return rings_at() + LastPage + 0x1000; }
static uint64_t asks(IpAsk what) { return ip_answer(ip_cpu_at(ip_hv, 0), what); }
/** A line of a shot. `first` 0: there was no record. */
static int shot_said(const char *name, uint32_t done, uint32_t records, uint64_t first)
{
    char line[200];
    sprintf_s(line, sizeof line, "HV:IP:IOMMU:SHOT=%s:DONE=%016X:RECORDS=%016X:FIRST=%016llX:AT=%016llX\r\n", name, done, records,
              (unsigned long long)first, (unsigned long long)(first ? target_at() : 0));
    return said(line);
}
static void a_pc(void)
{
    machine();
    ip_hv->hide.unit = 0x10002;
    ip_hv->hide.shut.place[0].at = Port;
    pc.there = pc.orders = 1;
}
#define READ_FIRST UINT64_C(0x2000000200000300)
#define WRITE_FIRST UINT64_C(0x2020000200000300)
static void the_link(void)
{
    a_pc();
    CHECK(!starts() && masters == 3);
    CHECK(asks(IpAskHidden) == (0x10000 | Port) && asks(IpAskUnitPlace) == 0x10002 && asks(IpAskRings) == rings_at() + LastPage);
    /* Other devices come out beside the last page of the rings, but for rings-open. */
    CHECK(go(Other, rings_at() + LastPage).how == UnitPasses);
    CHECK(go(Other, rings_at() + LastPage).to == (HV_IP_IOMMU == 10 ? rings_at() + LastPage : spare_of(rings_at() + LastPage)));
    CHECK(go(Other, target_at() + 0x1000).to == spare_of(target_at() + 0x1000) || HV_IP_IOMMU == 10);
#if HV_IP_IOMMU == 8
    CHECK(shot_said("READ", 1, 0, 0) && shot_said("WRITE", 1, 0, 0) && pc.targets == 1);
    CHECK(!asks(IpAskShotRead) && !asks(IpAskShotWrite) && asks(IpAskShotDone) == 1 && !asks(IpAskTargetKept));
    goes_on(__LINE__);
#else
    CHECK(shot_said("READ", 0, 1, READ_FIRST) && shot_said("WRITE", 0, 1, WRITE_FIRST) && !pc.targets);
    CHECK(asks(IpAskShotRead) == 1 && asks(IpAskShotWrite) == 1 && !asks(IpAskShotDone) && asks(IpAskTargetKept) == 1);
    CHECK(!ip_hv->unit.others && !ip_hv->unit.faults);
    goes_on(__LINE__);

    a_pc(); chip.tells = 1; /* a chip that says "done" behind a blocked access: the record counts, and not that */
    CHECK(!starts() && shot_said("READ", 1, 1, READ_FIRST) && !pc.targets && asks(IpAskTargetKept) == 1);
    CHECK(asks(IpAskShotWrite) >= 1);
    goes_on(__LINE__);

    a_pc(); pc.orders = 0; /* no frame comes at the right moment */
    CHECK(!starts() && shot_said("READ", 0, 1, READ_FIRST) && shot_said("WRITE", 0, 0, 0) && asks(IpAskTargetKept) == 1);
    pc.orders = 1;
    goes_on(__LINE__);

    a_pc(); chip.eager = 1; /* the frame goes to a buffer that the chip has fetched before */
    CHECK(!starts() && shot_said("READ", 0, 1, READ_FIRST) && shot_said("WRITE", 1, 0, 0) && asks(IpAskTargetKept) == 1);
    goes_on(__LINE__);

    a_pc(); chip.jams = 1; /* the blocked request stays open until the reset */
    CHECK(!starts() && said("HV:IP:IOMMU:SHOT=READ:") && said(":LEFT=NET MASTER\r\n"));
    goes_on(__LINE__);

    /* Where the chip cannot be started again the machine stops, and nothing more is sent. */
    a_pc(); chip.jams = 2;
    CHECK(starts() && said("HV:IP:STOP=NET MASTER\r\n") && frames == 2 && !(config[1] & 4) && !ip_hv->packets.link.ready);

    /* A record with the DomainID of the other devices' map is not the one that the shot has to leave. */
    a_pc(); chip.domain = IpIommuDomainAll;
    CHECK(starts() && said("HV:IP:STOP=LINK PORT DMA\r\n") && !(config[1] & 4) && !ip_hv->packets.link.ready);
    CHECK(shot_said("READ", 0, 0, 0) && said("HV:IP:IOMMU:EVENT=PAGE FAULT:DEVICE=0000000000000300:FIRST=2000000100000300:AT="));

    /* The port reads somewhere else too, with the key or with the shot: that is no part of the test. */
    for (unsigned n = 1; n <= 2; ++n) {
        a_pc(); chip.wild = n;
        CHECK(starts() && said("HV:IP:STOP=LINK PORT DMA\r\n") && said(":AT=0000000000006000\r\n") && !(config[1] & 4));
        CHECK(frames == n && !ip_hv->packets.link.ready);
    }
#endif
}
#endif
#endif

int main(void)
{
    if (VirtualAlloc((void *)REGION, RegionBytes, 0x3000, 4) != (void *)REGION) { /* reserve, commit; read and write */
        printf("ip_iommu_port_test: FAILED: no memory at %llX\n", REGION);
        return 1;
    }
    the_start();
#if HV_IP_IOMMU != 11
    the_guest();
    the_looks();
#endif
    the_link();
#if HV_IP_IOMMU == 4
    the_session();
#endif
    if (failures) { printf("ip_iommu_port_test: %d FAILED\n", failures); return 1; }
    printf("ip_iommu_port_test: ok\n");
    return 0;
}
