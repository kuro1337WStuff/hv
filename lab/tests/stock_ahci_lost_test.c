/* Host contract test for the bounce buffer of the AHCI model after a lost
 * backend transfer (firmware/stock_ahci.h: StockDiskLost, ahci_bounce_owned).
 * One PxCI write issues two command slots over plain memory standing for guest
 * RAM, with a fake backend. No device, VM or AHCI conformance is involved.
 *
 * cl /nologo /std:c11 /W4 /WX /TC lab\tests\stock_ahci_lost_test.c /Fobuild\stock_ahci_lost_test.obj /Febuild\stock_ahci_lost_test.exe */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uintptr_t UINTN;
typedef unsigned char BOOLEAN;
#define TRUE 1
#define FALSE 0
#pragma warning(disable: 4505)
#include "../../firmware/stock_ahci.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

enum { List=0x1000, Table0=0x2000, Table1=0x3000, Data0=0x10000, Data1=0x20000, RamBytes=0x40000 };
enum { ReadDmaExt=0x25, WriteDmaExt=0x35, Identify=0xec };

static uint8_t guest[RamBytes];
static unsigned calls;
static StockDiskResult first_result;

/* The first transfer ends as the case says; every later one succeeds. */
static StockDiskResult backend(BOOLEAN write, uint64_t lba, uint32_t sectors, uint8_t *buf)
{
    (void)write; (void)lba; (void)sectors; (void)buf;
    return calls++ ? StockDiskOk : first_result;
}
static void put32(uint32_t at, uint32_t v) { memcpy(guest+at,&v,4); }
/* One-sector command in @p slot with its command table and one data region. */
static void command(unsigned slot, uint32_t table, uint8_t cmd, uint32_t data)
{
    put32(List+slot*32,1u<<16); /* one data region */
    put32(List+slot*32+8,table);
    guest[table]=0x27; guest[table+2]=cmd; guest[table+4]=(uint8_t)(slot+1); guest[table+12]=1;
    put32(table+0x80,data);
    put32(table+0x80+12,511);
}
static int filled(const uint8_t *p, uint8_t value)
{
    for (unsigned i=0;i<512;++i) if (p[i]!=value) return 0;
    return 1;
}
/* Two slots in one PxCI write; @p result is how the first transfer ends. */
static int issue(StockDiskResult result, uint8_t cmd0, uint8_t cmd1, AhciState *a)
{
    Q35LowRam ram={0};
    Q35PciConfig pci={0};
    uint32_t value=3;
    memset(guest,0,sizeof(guest));
    memset(ahci_bounce,0,sizeof(ahci_bounce));
    memset(a,0,sizeof(*a));
    memset(guest+Data0,0xaa,512);
    memset(guest+Data1,0xbb,512);
    ram.backing_pa=(uint64_t)(UINTN)guest;
    a->pxclb=List;
    command(0,Table0,cmd0,Data0);
    command(1,Table1,cmd1,Data1);
    ahci_bounce_owned=FALSE; calls=0; first_result=result;
    return stock_ahci_mmio(a,&pci,backend,&ram,0x138,4,0,&value)==1 && !a->pxci && a->cmd_count==2;
}

int main(void)
{
    AhciState a;
    /* Lost write, then a write: the second must not reach the buffer or the backend. */
    CHECK(issue(StockDiskLost,WriteDmaExt,WriteDmaExt,&a));
    CHECK(calls==1 && a.cmd_fail==2 && filled(ahci_bounce,0xaa));
    CHECK(issue(StockDiskError,WriteDmaExt,WriteDmaExt,&a));
    CHECK(calls==2 && a.cmd_fail==1 && filled(ahci_bounce,0xbb));
    /* Lost write, then IDENTIFY, the other writer of the buffer. */
    CHECK(issue(StockDiskLost,WriteDmaExt,Identify,&a));
    CHECK(calls==1 && a.cmd_fail==2 && filled(ahci_bounce,0xaa) && filled(guest+Data1,0xbb));
    CHECK(issue(StockDiskOk,WriteDmaExt,Identify,&a));
    CHECK(calls==1 && !a.cmd_fail && guest[Data1]==0x40 && guest[Data1+1]==0 && !filled(guest+Data1,0xbb));
    /* A lost read reaches guest memory in neither slot. */
    CHECK(issue(StockDiskLost,ReadDmaExt,ReadDmaExt,&a));
    CHECK(calls==1 && a.cmd_fail==2 && filled(guest+Data0,0xaa) && filled(guest+Data1,0xbb));
    puts("PASS stock_ahci_lost: the bounce buffer is left alone after a lost transfer");
    return 0;
}
