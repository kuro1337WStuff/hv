/** @file Host-only Q35 discovery-port checks; no guest instruction execution. */
#include <stdint.h>
#include <stdio.h>
/* UEFI 2.11 §2.3.1 base types the board headers expect from the EFI prelude. */
typedef unsigned char BOOLEAN;
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
#define FALSE 0
#define TRUE 1
#include "../../firmware/stock_pei_ports.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr,"line %d: %s\n",__LINE__,#expr); return 1; } } while (0)
static int out(StockPeiPorts *board, uint16_t port, unsigned bytes, uint32_t v)
{
    return stock_pei_port(board,port,bytes,0,&v);
}
static int read_eq(StockPeiPorts *board, uint16_t port, unsigned bytes, uint32_t expected)
{
    uint32_t value = ~expected;
    return stock_pei_port(board,port,bytes,1,&value) && value == expected;
}
static uint64_t elapsed(void *context) { return *(const uint64_t *)context; }

static StockXapic vapic=STOCK_XAPIC_COLD; /* the one vCPU's local APIC (StockVcpu.apic) */
static int mmio_eq(StockPeiPorts *b, uint64_t gpa, unsigned bytes, uint32_t expected)
{
    uint32_t value=~expected;
    return stock_pei_mmio(b,&vapic,gpa,bytes,1,&value) && value==expected;
}
static int mmio_write(StockPeiPorts *b, uint64_t gpa, unsigned bytes, uint32_t value)
{
    return stock_pei_mmio(b,&vapic,gpa,bytes,0,&value);
}
static int read_refused(StockPeiPorts *b, uint64_t gpa, unsigned bytes)
{
    uint32_t value=0xcafef00d;
    return !stock_pei_mmio(b,&vapic,gpa,bytes,1,&value) && value==0xcafef00d;
}

/* Exercise independent boards through their bus interfaces, not C fields.
 * Literal addresses follow the firmware/data sheets rather than the decoder. */
static int windows(Q35LowRam *ram_a, Q35LowRam *ram_b)
{
    StockPeiPorts a=STOCK_PEI_COLD(ram_a), b=STOCK_PEI_COLD(ram_b);
    const uint64_t gcs=0xfed1f410, did=0xe0000002, low=0xe0000060, high=0xe0000064;
    const uint64_t pm=0xe00f8040, acpi=0xe00f8044, rcba=0xe00f80f0;
    uint32_t guard=0xcafef00d;
    uint64_t ns=UINT64_C(1000000000);
    CHECK(read_refused(&a,gcs,4) && read_refused(&a,did,2));
    CHECK(!mmio_write(&a,pm,4,0x601));
    CHECK(out(&a,0xcf8,4,0x80000060) && read_eq(&a,0xcfc,4,0xb0000000));
    CHECK(out(&a,0xcf8,4,0x8000f8f0) && read_eq(&a,0xcfc,4,0));

    /* PlatformMiscInitialization followed by PciExBarInitialization. */
    CHECK(out(&a,0xcfc,4,0xfed1c001) && mmio_eq(&a,gcs,4,0x20));
    CHECK(out(&a,0xcf8,4,0x80000060) && out(&a,0xcfc,4,0));
    CHECK(out(&a,0xcf8,4,0x80000064) && out(&a,0xcfc,4,0));
    CHECK(read_refused(&a,did,2));
    CHECK(out(&a,0xcf8,4,0x80000060) && out(&a,0xcfc,4,0xe0000001));
    CHECK(mmio_eq(&a,did,2,0x29c0) && mmio_eq(&a,rcba,4,0xfed1c001));
    CHECK(mmio_eq(&a,low,4,0xe0000001) && mmio_eq(&a,high,4,0));
    CHECK(read_refused(&b,did,2) && read_refused(&b,gcs,4));

    /* ECAM must neither consult nor change CF8; PMBASE and ACPI_CNTL
     * must not bypass PCI width, remap or live clock requirements. */
    CHECK(out(&a,0xcf8,4,0x8000f840) && read_eq(&a,0xcfc,4,1));
    CHECK(out(&a,0xcfc,4,0x601) && mmio_eq(&a,pm,4,0x601));
    CHECK(!mmio_write(&a,pm,4,0x681) && !mmio_write(&a,acpi,1,0x80));
    CHECK(mmio_eq(&a,acpi,1,0) && read_eq(&a,0xcf8,4,0x8000f840));
    a.elapsed_ns=elapsed; a.clock_context=&ns;
    CHECK(mmio_write(&a,pm,4,0) && read_eq(&a,0xcfc,4,1));
    CHECK(!mmio_write(&a,acpi,1,0x80) && mmio_write(&a,pm,4,0x601));
    CHECK(!mmio_write(&a,acpi,1,0x81) && mmio_write(&a,acpi,1,0x80));
    CHECK(!mmio_write(&a,pm,4,0) && read_eq(&a,0x608,4,3579545));
    CHECK(out(&a,0xcf8,4,0x8000f844) && read_eq(&a,0xcfc,1,0x80));
    CHECK(out(&a,0xcfc,1,0) && mmio_eq(&a,acpi,1,0));
    CHECK(!stock_pei_port(&a,0x608,4,1,&guard) && guard==0xcafef00d);
    CHECK(out(&b,0xcf8,4,0x8000f840) && read_eq(&b,0xcfc,4,1));

    /* No short access, misalignment, crossed data lane, extended config
     * offset, foreign function/bus or truncated 64-bit GPA may alias. */
    CHECK(!mmio_write(&a,did,2,0) && mmio_eq(&a,did,1,0xc0));
    CHECK(read_refused(&a,pm+1,4) && read_refused(&a,pm,2) && read_refused(&a,acpi,4));
    /* Inside the enabled window an aligned read always completes, as a
     * bus scan requires (q35_pci_register): an absent function reads all
     * ones and a modelled function's extended config space reads zero.
     * Neither aliases PMBASE; a write to an absent function is dropped. */
    CHECK(mmio_eq(&a,pm+0x100,4,0) && mmio_eq(&a,pm+0x1000,4,0xffffffff));
    CHECK(mmio_eq(&a,pm+0x100000,4,0xffffffff) && mmio_eq(&a,pm+0x1000-0x40,2,0xffff));
    CHECK(mmio_write(&a,pm+0x1000,4,0x1234) && mmio_eq(&a,pm+0x1000,4,0xffffffff) &&
          mmio_eq(&a,pm,4,0x601));
    /* Still refused: misaligned or 8-byte scans, a GPA past 4 GiB, and any
     * scan on a board whose ECAM window is not enabled. */
    CHECK(read_refused(&a,pm+0x1002,4) && read_refused(&a,pm+0x1001,2) &&
          read_refused(&a,pm+0x1000,8));
    CHECK(read_refused(&a,pm+UINT64_C(0x100000000),4) && read_refused(&b,pm+0x1000,4));
    CHECK(read_refused(&a,0xefffffff,2) && read_refused(&a,did+0x10000000,2));
    CHECK(read_refused(&a,gcs,1) && read_refused(&a,gcs+1,4) && read_refused(&a,gcs,8));
    CHECK(read_refused(&a,gcs+0x4000,4) && read_refused(&a,gcs-0x4000,4));
    CHECK(read_refused(&a,gcs+UINT64_C(0x100000000),4) && !mmio_write(&a,gcs,4,0));
    CHECK(out(&a,0xcf8,4,0x8000f840) && !out(&a,0xcfd,4,0) && !out(&a,0xcfc,2,0));
    /* Byte lane +1 selects the unmodelled LPC register 0x45: the write is
     * dropped, not aliased onto ACPI_CNTL (checked below); a misaligned
     * word on that lane is still refused. */
    CHECK(out(&a,0xcf8,4,0x8000f844) && out(&a,0xcfd,1,0x80) && !out(&a,0xcfd,2,0x80) &&
          read_eq(&a,0xcfc,1,0));
    CHECK(out(&a,0xcf8,4,0xf840) && !out(&a,0xcfc,4,0) && mmio_eq(&a,pm,4,0x601));
    CHECK(read_eq(&a,0xcf8,4,0xf840) && mmio_eq(&a,acpi,1,0));

    /* Refused overlaps (RAM, flash, other device), length, reserved bits,
     * high addresses and wrong widths leave both enabled windows intact. */
    CHECK(!mmio_write(&a,rcba,4,0x200001) && !mmio_write(&a,rcba,4,0xffc00001));
    CHECK(!mmio_write(&a,rcba,4,0xe0000001) && !mmio_write(&a,rcba,4,0xfed1c003));
    CHECK(!mmio_write(&a,low,4,0x40000001) && !mmio_write(&a,low,4,0xf0000001));
    CHECK(!mmio_write(&a,low,4,0xe0000003) && !mmio_write(&a,low,4,0xe0000006));
    CHECK(!mmio_write(&a,high,4,1) && !mmio_write(&a,low,2,0));
    CHECK(mmio_eq(&a,gcs,4,0x20) && mmio_eq(&a,rcba,4,0xfed1c001));
    CHECK(mmio_eq(&a,low,4,0xe0000001) && mmio_eq(&a,high,4,0));

    CHECK(mmio_write(&a,rcba,4,0xfed1c000) && read_refused(&a,gcs,4));
    CHECK(out(&a,0xcf8,4,0x8000f8f0) && read_eq(&a,0xcfc,4,0xfed1c000));
    CHECK(out(&a,0xcfc,4,0xfed1c001) && mmio_eq(&a,gcs,4,0x20));
    CHECK(mmio_write(&a,low,4,0xe0000000) && read_refused(&a,pm,4));
    CHECK(!mmio_write(&a,low,4,0xe0000001) && mmio_eq(&a,gcs,4,0x20));
    CHECK(out(&a,0xcf8,4,0x80000064) && !out(&a,0xcfc,4,1) && read_eq(&a,0xcfc,4,0));
    CHECK(out(&a,0xcf8,4,0x80000060) && read_eq(&a,0xcfc,4,0xe0000000));
    CHECK(out(&a,0xcfc,4,0xe0000001) && mmio_eq(&a,pm,4,0x601));
    CHECK(mmio_write(&a,rcba,4,0) && read_refused(&a,gcs,4));
    CHECK(mmio_write(&a,low,4,0) && read_refused(&a,did,2) && read_eq(&a,0xcfc,4,0));
    return 0;
}

/* A checked two-byte host destination, not an L2 memory translation. */
typedef struct { uint8_t bytes[2]; unsigned committed, writable; } ByteSink;
static int receive(void *context, uint8_t byte)
{
    ByteSink *sink=context;
    if (sink->committed>=sink->writable) return 0;
    sink->bytes[sink->committed++]=byte;
    return 1;
}

/* The disk controller's interrupt, pin 16: a command that the drive fails
 * interrupts through PxIE bit 30 alone, not without it and not while GHC.IE is
 * clear. The command is a FLUSH CACHE without a data region. */
static StockDiskResult failing_disk(StockDiskOp op, uint64_t lba, uint32_t sectors, uint8_t *buf)
{
    (void)op; (void)lba; (void)sectors; (void)buf;
    return StockDiskError;
}
static int disk_error_interrupt(void)
{
    static uint8_t memory[0x3000]; /* command list at 1000h, command table at 2000h */
    Q35LowRam ram={0};
    ram.backing_pa=(uint64_t)(uintptr_t)memory;
    memory[0x1000]=5; memory[0x1009]=0x20; memory[0x2000]=0x27; memory[0x2001]=0x80; memory[0x2002]=0xe7;
    const uint32_t Abar=0xc1000000u;
    static const struct { uint32_t ghc, enable; int taken; } cases[]={{2,1u<<30,1},{2,1,0},{0,1u<<30,0}};
    for (unsigned i=0;i<3;++i) {
        StockPeiPorts b=STOCK_PEI_COLD(&ram);
        b.pci.ahci_bar=Abar; b.pci.ahci_cmd=2; b.ioapic.redir[16*2]=0x61; b.disk_rw=failing_disk;
        vapic.irr[3]=0;
        CHECK(mmio_write(&b,Abar+0x100,4,0x1000));
        CHECK(mmio_write(&b,Abar+4,4,cases[i].ghc) && mmio_write(&b,Abar+0x114,4,cases[i].enable));
        CHECK(mmio_write(&b,Abar+0x118,4,1) && mmio_write(&b,Abar+0x138,4,1));
        CHECK(b.ahci.cmd_fail==1 && mmio_eq(&b,Abar+0x110,4,1u<<30));
        CHECK(vapic.irr[3]==(cases[i].taken?2u:0u));
        /* Clearing IS alone leaves PxIS pending: the interrupt comes again. */
        vapic.irr[3]=0;
        CHECK(mmio_write(&b,Abar+8,4,1) && vapic.irr[3]==(cases[i].taken?2u:0u));
        CHECK(mmio_write(&b,Abar+0x110,4,1u<<30) && mmio_write(&b,Abar+8,4,1) && mmio_eq(&b,Abar+8,4,0));
        vapic.irr[3]=0;
        CHECK(mmio_eq(&b,Abar+8,4,0) && !vapic.irr[3]);
    }
    vapic.irr[3]=0;
    return 0;
}

/* Every port write that asks for a reset, a power-off or a sleep state, and the
 * neighbouring writes that must not. The ACPI block is at 600h. */
static int power_requests(Q35LowRam *ram)
{
    static const struct { uint16_t port; uint8_t bytes; uint32_t first, second; uint8_t power; } cases[]={
        {0xcf9,1,0x02,0x06,StockPowerCf9}, {0xcf9,1,0x00,0x0e,StockPowerCf9}, {0xcf9,1,0x02,0x04,StockPowerCf9},
        {0xcf9,1,0x02,0x0a,StockPowerNone}, {0x64,1,0xfe,0xfe,StockPowerKbc}, {0x64,1,0xad,0xff,StockPowerNone},
        {0x60,1,0xfe,0xfe,StockPowerNone}, {0x92,1,0x02,0x03,StockPowerPort92}, {0x92,1,0x02,0x01,StockPowerPort92},
        {0x604,2,0x1c00,0x3c00,StockPowerOff}, {0x604,2,0x0001,0x2001,StockPowerOff}, {0x604,2,0x1c01,0x0001,StockPowerNone},
        {0x604,2,0x0000,0x3400,StockPowerSleep}, {0x604,4,0x1c00,0x3c00,StockPowerOff}, {0x605,1,0x1c,0x3c,StockPowerOff},
        {0x605,1,0x18,0x38,StockPowerSleep}, {0x602,2,0x0000,0x2000,StockPowerNone},
    };
    for (unsigned i=0;i<sizeof cases/sizeof cases[0];++i) {
        StockPeiPorts b=STOCK_PEI_COLD(ram);
        b.pci.acpi_enable=0x80; b.pci.pm_base=0x600;
        if (cases[i].first!=cases[i].second) CHECK(out(&b,cases[i].port,cases[i].bytes,cases[i].first) && !b.power);
        CHECK(out(&b,cases[i].port,cases[i].bytes,cases[i].second) && b.power==cases[i].power);
        CHECK(!stock_power_stop(b.power)==(cases[i].power==StockPowerNone));
    }
    /* What is read back: CF9h bits 3:1, and PM1_CNT without SLP_EN, GBL_RLS and
     * bits 15:14. A byte write leaves the other byte alone. */
    StockPeiPorts b=STOCK_PEI_COLD(ram);
    b.pci.acpi_enable=0x80; b.pci.pm_base=0x600;
    CHECK(read_eq(&b,0xcf9,1,0) && out(&b,0xcf9,1,0xfb) && read_eq(&b,0xcf9,1,0x0a) && !b.power);
    CHECK(out(&b,0x604,2,0x3c01) && read_eq(&b,0x604,2,0x1c01) && read_eq(&b,0x605,1,0x1c) && read_eq(&b,0x604,4,0x1c01));
    CHECK(!out(&b,0xcf9,2,6));
    StockPeiPorts c=STOCK_PEI_COLD(ram);
    c.pci.acpi_enable=0x80; c.pci.pm_base=0x600;
    CHECK(out(&c,0x604,2,0xdc07) && read_eq(&c,0x604,2,0x1c03) && !c.power);
    CHECK(out(&c,0x604,1,0x01) && read_eq(&c,0x604,2,0x1c01));
    CHECK(out(&c,0x605,1,0x14) && read_eq(&c,0x604,2,0x1401) && !c.power);
    return 0;
}

int main(void)
{
    Q35LowRam ram_a={0}, ram_b={0};
    StockPeiPorts a=STOCK_PEI_COLD(&ram_a), b=STOCK_PEI_COLD(&ram_b);
    uint32_t untouched=0xcafef00d;
    CHECK(!stock_pei_port(&a,0xcd8,4,1,&untouched) && untouched==0xcafef00d);
    CHECK(q35_low_ram_bind(&ram_a,0x200000,Q35_LOW_DRAM_BYTES));
    CHECK(q35_low_ram_bind(&ram_b,UINT64_C(0x100000000),Q35_LOW_DRAM_BYTES));
    CHECK(windows(&ram_a,&ram_b)==0);
    CHECK(disk_error_interrupt()==0);
    CHECK(power_requests(&ram_a)==0);
    uint32_t control=0;
    CHECK(stock_pei_port(&a,0x92,1,1,&control) && control==2);
    CHECK(out(&a,0x92,1,control|2) && out(&a,0x92,1,0xffffff02u));
    CHECK(!out(&a,0x92,1,0) && !out(&a,0x92,1,0x82) && !a.power);
    CHECK(!out(&a,0x92,2,2) && !stock_pei_port(&a,0x92,2,1,&untouched));
    CHECK(untouched==0xcafef00d && read_eq(&a,0x92,1,2));
    /* Run SEC's two OUT8s from fresh state. Each device, and each board,
     * retains its own mask; wide transactions may not spill to a neighbor. */
    CHECK(read_eq(&a,0x21,1,0) && read_eq(&a,0xa1,1,0));
    CHECK(out(&a,0x21,1,0xff) && read_eq(&a,0xa1,1,0));
    CHECK(out(&a,0xa1,1,0xff) && read_eq(&a,0x21,1,0xff) && read_eq(&a,0xa1,1,0xff));
    CHECK(read_eq(&b,0x21,1,0) && read_eq(&b,0xa1,1,0));
    CHECK(!out(&a,0x21,2,0) && !out(&a,0xa0,2,0x11));
    CHECK(!stock_pei_port(&a,0xa1,2,1,&untouched) && untouched==0xcafef00d);
    CHECK(read_eq(&a,0x21,1,0xff) && read_eq(&a,0xa1,1,0xff));
    /* The OS reprograms the pair with its own vector bases. ICW1 clears
     * only that chip's mask (8259A initialization sequence); a restart or
     * an OCW in the middle of ICW2-4 is refused and changes nothing; the
     * other chip and the other board are untouched. */
    CHECK(out(&a,0xa0,1,0x11) && !out(&a,0xa0,1,0x11) && !out(&a,0xa0,1,0x20));
    CHECK(read_eq(&a,0x21,1,0xff) && read_eq(&b,0xa1,1,0));
    CHECK(out(&a,0xa1,1,0x70) && !out(&a,0xa0,1,0x0b) && out(&a,0xa1,1,0x02) &&
          out(&a,0xa1,1,0x01));
    CHECK(read_eq(&a,0xa1,1,0) && read_eq(&a,0x21,1,0xff));
    /* Ready again: the data port is the mask, and an EOI or read-register
     * command is accepted without touching either mask. */
    CHECK(out(&a,0xa1,1,0xff) && out(&a,0xa0,1,0x20) && out(&a,0x20,1,0x0b));
    CHECK(!out(&a,0x20,2,0x20) && read_eq(&a,0x21,1,0xff) && read_eq(&a,0xa1,1,0xff));
    uint64_t ns = 0;
    CHECK(!stock_pei_port(&a,0x608,4,1,&untouched) && untouched==0xcafef00d);
    CHECK(out(&a,0xcf8,4,0x80000000) && read_eq(&a,0xcfe,2,0x29c0));
    CHECK(!out(&a,0xcfe,2,0x1234) && !read_eq(&b,0xcfe,2,0x29c0));
    CHECK(out(&a,0xcf8,4,0x8000f840) && read_eq(&a,0xcfc,4,1));
    CHECK(!out(&a,0xcfc,4,0xcf81) && read_eq(&a,0xcfc,4,1));
    CHECK(out(&a,0xcfc,4,0x601) && read_eq(&a,0xcfc,4,0x601));
    CHECK(out(&a,0xcf8,4,0x8000f844) && read_eq(&a,0xcfc,1,0));
    CHECK(!out(&a,0xcfc,1,0x80)); /* No clock bound: cannot expose a stopped timer. */
    a.elapsed_ns=elapsed; a.clock_context=&ns;
    CHECK(!out(&a,0xcfc,1,0x81) && out(&a,0xcfc,1,0x80));
    CHECK(read_eq(&a,0x608,4,0) && !out(&a,0x608,4,0));
    CHECK(!stock_pei_port(&a,0x608,2,1,&untouched) && untouched==0xcafef00d);
    ns=279; CHECK(read_eq(&a,0x608,4,0));
    ns=280; CHECK(read_eq(&a,0x608,4,1) && read_eq(&a,0x608,4,1));
    ns=UINT64_C(5000000000); CHECK(read_eq(&a,0x608,4,(5u*3579545u)&0xffffffu));
    CHECK(out(&a,0xcf8,4,0x8000f840) && !out(&a,0xcfc,4,0));
    /* Absent 00:02.0 scans as all ones through CFC, as through ECAM. With
     * the CF8 enable bit clear the data port decodes nothing. */
    CHECK(out(&a,0xcf8,4,0x80001000) && read_eq(&a,0xcf8,4,0x80001000));
    CHECK(read_eq(&a,0xcfc,4,0xffffffff) && read_eq(&a,0xcfe,2,0xffff));
    CHECK(out(&a,0xcf8,4,0x00001000));
    CHECK(!stock_pei_port(&a,0xcfc,4,1,&untouched) && untouched==0xcafef00d);
    CHECK(out(&a,0xcf8,4,0x8000f844) && out(&a,0xcfc,1,0));
    CHECK(!stock_pei_port(&a,0x608,4,1,&untouched) && untouched==0xcafef00d);
    CHECK(out(&b,0xcf8,4,0x8000f840) && read_eq(&b,0xcfc,4,1));

    CHECK(out(&a,0x510,2,0) && read_eq(&a,0x511,1,'Q'));
    CHECK(out(&b,0x510,2,1) && read_eq(&b,0x511,1,1));
    CHECK(!out(&a,0x510,1,5) && !out(&a,0x511,1,0xff));
    CHECK(!stock_pei_port(&a,0x511,2,1,&untouched) && untouched==0xcafef00d);
    CHECK(read_eq(&a,0x511,1,'E') && read_eq(&a,0x511,1,'M') && read_eq(&a,0x511,1,'U'));
    for (unsigned i=0;i<260;++i) CHECK(read_eq(&a,0x511,1,0));
    CHECK(out(&a,0x510,2,0) && read_eq(&a,0x511,1,'Q'));
    for (unsigned i=0;i<3;++i) CHECK(read_eq(&b,0x511,1,0));

    ByteSink sink={{0,0xff},0,1};
    CHECK(out(&a,0x510,2,0) && stock_fw_cfg_input(&a,receive,&sink));
    CHECK(!stock_fw_cfg_input(&a,receive,&sink) && sink.committed==1 &&
          sink.bytes[0]=='Q' && sink.bytes[1]==0xff);
    sink.writable=2;
    CHECK(stock_fw_cfg_input(&a,receive,&sink) && sink.committed==2 && sink.bytes[1]=='E');
    CHECK(read_eq(&a,0x511,1,'M')); /* Same stream as scalar IN, no lost/replayed byte. */

    /* The pinned Read16 reads two ordered bytes, not a 16-bit IN. */
    CHECK(out(&a,0x510,2,5) && read_eq(&a,0x511,1,1) && read_eq(&a,0x511,1,0));
    CHECK(out(&a,0xcd8,4,0) && out(&a,0xcd8,4,0) && out(&a,0xcdd,1,0));
    CHECK(read_eq(&a,0xcd8,4,UINT32_MAX));
    CHECK(!stock_pei_port(&a,0xcd8,1,1,&untouched) && untouched==0xcafef00d);
    CHECK(!out(&a,0x514,4,0x200000) && !out(&a,0x518,4,0x400000));

    /* File directory (QEMU fw_cfg: big-endian count, then 64-byte entries
     * of size, select, reserved, name): etc/ramfb, the ACPI tables blob
     * and its loader script. The first entry is the 28-byte ramfb latch.
     * Until stock_acpi_build() has run, the directory reads as zeros (no
     * files) however often it is read; item 5 does not depend on it. */
    CHECK(out(&a,0x510,2,0x19));
    for (unsigned i=0;i<8;++i) CHECK(read_eq(&a,0x511,1,0));
    CHECK(out(&a,0x510,2,5) && read_eq(&a,0x511,1,1) && read_eq(&a,0x511,1,0));
    CHECK(out(&a,0x510,2,0x19) && read_eq(&a,0x511,1,0));
    CHECK(!stock_acpi_build(1));
    CHECK(out(&a,0x510,2,0x19));
    {
        static const uint8_t head[]={0,0,0,3, 0,0,0,28, 0,0x22, 0,0,
                                     'e','t','c','/','r','a','m','f','b',0};
        for (unsigned i=0;i<sizeof(head);++i) CHECK(read_eq(&a,0x511,1,head[i]));
    }
    /* The directory is read-only, a write-only-latch item rejects bytes
     * past its 28, and an unknown item reads as zeros. */
    CHECK(!out(&a,0x511,1,0x5a));
    CHECK(out(&a,0x510,2,0x22));
    for (unsigned i=0;i<28;++i) CHECK(out(&a,0x511,1,0));
    CHECK(!out(&a,0x511,1,0));
    CHECK(out(&a,0x510,2,0xffff) && read_eq(&a,0x511,1,0));
    CHECK(out(&a,0x70,1,0x35) && read_eq(&a,0x71,1,0x7f));
    CHECK(!out(&a,0x71,1,0x00) && read_eq(&a,0x71,1,0x7f));
    CHECK(!q35_low_ram_bind(&ram_a,0,Q35_LOW_DRAM_BYTES));
    CHECK(!stock_pei_port(&a,0x71,1,1,&untouched) && untouched==0xcafef00d);
    CHECK(!stock_fw_cfg_input(&a,receive,&sink));
    CHECK(out(&b,0x510,2,0) && read_eq(&b,0x511,1,'Q'));
    puts("stock PEI ports: fw_cfg signature, PIO revision, one BSP, three-file directory; no hotplug or DMA");
    return 0;
}
