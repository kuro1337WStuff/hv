/** @file Host test of the image that has an IOMMU and a network port of its own: IpHostStart() and IpExit() run here as they
 * are, with the model of the unit (ip_iommu_model.h) and a chip that only answers.
 *   The unit translates, with nothing left of what it has read before, when the driver touches the chip for the first time
 *   and when the key is made. If it does not start, nobody touches the chip and there is no key.
 *   While the guest runs, a blocked access of the port stops the machine by name at an exit, and one of another device is a
 *   line and no stop.
 * What the maps hold is tested in ip_iommu_map_test.c, and the reading of the log in ip_iommu_take_test.c.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_iommu_port_test.c */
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
#define HV_IP_PORT_ID 0x10d38086
#define HV_IP_LINK 1
#define HV_IP_PACKETS 1
#define HV_IP_IOMMU 4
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
#define __readdr(n) UINT64_C(0)
#define __writedr(n, value) ((void)(value))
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

enum { Port = 0x0300, Other = 0x0018, Tables = 64, RegionBytes = 0x4000000 };
#define REGION UINT64_C(0x103e000000) /* below 1 TiB, for the unit of the bench puts out 40 bits */
#define BAR 0xfe600000u

static unsigned touches, keys, masters; /* of the chip; words of the key; transfers switched on */
static const char *early;               /* the first of them that came while the unit did not protect */
static uint64_t made_tsc(void)
{
    if (masters) unit.now += 1000000; /* the wait for a PC that never comes: 1 ms for each reading */
    return tsc();
}
/** The unit has to be on, with nothing stale, and the port has its rings and not what lies in front of them. */
static void protects(const char *what)
{
    const uint64_t rings = (uint64_t)IP_NET_RINGS(ip_hv);
    const UnitGo its = go(Port, rings), out = go(Port, rings - 8);
    if (unit.control & 1 && !unit.stale_devices && !unit.stale_domains && its.how == UnitPasses && its.to == rings &&
        out.how == UnitFaults) return;
    if (!early) early = what;
}
static int made_random(unsigned __int64 *value)
{
    protects("the key");
    *value = UINT64_C(0x9e3779b97f4a7c15) * ++keys;
    return 1;
}

/** A chip that does at once what it is told (the pages are in ip_net_82574.h). */
static uint32_t registers[IpNetRegisters / 4], config[64];
static uint32_t chip_read(uint32_t at)
{
    ++touches;
    protects("a register of the chip");
    switch (at) {
    case IpNetStatus: return IpNetUp;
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
    registers[at / 4] = at == IpNetCtrl ? value & ~(uint32_t)IpNetReset : value;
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

/* ---- the machine ---- */
static void *pages(size_t bytes)
{
    void *at = _aligned_malloc(bytes, 0x1000);
    if (!at) { puts("failed: no memory"); exit(1); }
    return memset(at, 0, bytes);
}
/** One processor, a unit that is off, and tables for it as the loader makes them. */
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
    config[0] = HV_IP_PORT_ID;
    config[4] = BAR;
    touches = keys = masters = 0;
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
    d->port = Port;
    d->rings.start = (uint64_t)IP_NET_RINGS(hv);
    d->rings.bytes = IP_NET_BYTES;
    d->hiddens = d->closeds = 1;
    d->hidden[0].start = REGION;
    d->hidden[0].bytes = u->at + u->bytes - REGION;
    d->hidden[0].shown = REGION + d->hidden[0].bytes;
    d->closed[0].start = 0x7e123000;
    d->closed[0].bytes = 0x1000;
    if (2 * d->hidden[0].bytes > RegionBytes) { puts("failed: the region is too small"); exit(1); }
    StockNptPool pool = {(UINT64 *)(u->mark + 0x1000), u->mark + 0x1000, Tables, 0};
    const char *why = ip_iommu_build(d, &pool, (uint64_t *)d->devices);
    if (!why) why = ip_iommu_check(d, ip_unit_page, u, &u->seen).why;
    if (why) { printf("failed: the tables: %s\n", why); exit(1); }
}
static int said(const char *line) { return strstr(ip_log.ring, line) != 0; }

/** The start of processor 0, up to the stop in which it ends without a PC. */
static void starts(void)
{
    if (!setjmp(stopped)) {
        (void)IpHostStart(&ip_cpu_at(ip_hv, 0)->start);
        CHECK(!"a start without a PC ends in a stop");
    }
}
static void the_start(void)
{
    machine();
    starts();
    CHECK(said("HV:IP:IOMMU:ON=0000000000000001") && said("HV:IP:STOP=LINK NO PC\r\n"));
    CHECK(touches && keys == IpHmacKey / 8 && masters == 1 && !unit.broken && unit.control & 1);
    if (early) { printf("FAIL: the unit does not protect yet, and somebody uses %s\n", early); ++failures; }

    machine();
    unit.still = 0x10; /* it never says that it takes commands */
    starts();
    CHECK(said("HV:IP:STOP=IOMMU NOT RUNNING\r\n") && !touches && !keys);
}

/** The guest runs and exits, INVD (AMD APM vol. 2, 24593 Rev. 3.46, p. 1262). @return 1: the machine has stopped. */
static int leaves(void)
{
    IpCpu *c = ip_cpu_at(ip_hv, 0);
    unit.now += 20000000; /* 20 ms: longer than two looks lie apart */
    ip_vmcb_put64(c->vmcb, 0x070, 0x76);
    ip_vmcb_put64(c->vmcb, 0x0a8, 0);
    ip_vmcb_put64(c->vmcb, 0x578, 0x1000);
    ip_vmcb_put64(c->vmcb, 0x0c8, 0x1002); /* nRIP */
    if (setjmp(stopped)) return 1;
    (void)IpExit(&c->start);
    return 0;
}
/** The record of a page that is not present (48882 Rev. 3.11 p. 153). */
static void faults(uint32_t device, uint64_t domain, uint64_t at) { unit_event(UINT64_C(2) << 60 | domain << 32 | device, at); }
static void the_guest(void)
{
    machine();
    CHECK(!ip_unit_start(&ip_hv->unit, &ip_hv->clock));
    CHECK(!leaves());
    faults(Other, IpIommuDomainAll, 0x5000);
    CHECK(!leaves() && said("HV:IP:IOMMU:EVENT=PAGE FAULT:DEVICE=0000000000000018"));
    CHECK(!leaves());

    /* Not in the middle of a line that the loader or the guest sends in pieces, but at the next exit. */
    faults(Port, IpIommuDomainPort, 0x6000);
    ip_cpu_at(ip_hv, 0)->used = 1;
    CHECK(!leaves());
    ip_cpu_at(ip_hv, 0)->used = 0;
    CHECK(leaves() && said("HV:IP:IOMMU:EVENT=PAGE FAULT:DEVICE=0000000000000300") && said("HV:IP:STOP=LINK PORT DMA\r\n"));
    CHECK(!unit.broken && !touches);
}

int main(void)
{
    if (VirtualAlloc((void *)REGION, RegionBytes, 0x3000, 4) != (void *)REGION) { /* reserve, commit; read and write */
        printf("ip_iommu_port_test: FAILED: no memory at %llX\n", REGION);
        return 1;
    }
    the_start();
    the_guest();
    if (failures) { printf("ip_iommu_port_test: %d FAILED\n", failures); return 1; }
    printf("ip_iommu_port_test: ok\n");
    return 0;
}
