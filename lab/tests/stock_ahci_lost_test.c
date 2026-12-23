/* Host contract test for the bounce buffer of the AHCI model after a lost
 * backend transfer (firmware/stock_ahci.h: StockDiskLost, ahci_bounce_owned).
 * One PxCI write issues two command slots over plain memory standing for guest
 * RAM, with a fake backend; one case loses the second 64 KiB transfer of a
 * longer command. No device, VM or AHCI conformance is involved.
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

enum { List=0x1000, Table0=0x2000, Table1=0x3000, Data0=0x10000, Data1=0x40000, RamBytes=0xb0000 };
enum { ReadDmaExt=0x25, WriteDmaExt=0x35, Identify=0xec, StandbyImmediate=0xe0, FlushCache=0xe7, FlushCacheExt=0xea,
       SetFeatures=0xef, Standby=0xe2, Sleep=0xe6 };

static uint8_t guest[RamBytes];
static unsigned calls, odd_call;
static StockDiskResult odd_result;
static StockDiskOp last_op;
static uint64_t sectors_moved;
static uint8_t feature; /* FEATURE field of slot 0 */
static int drive_cache; /* the drive has a volatile write cache */
static uint64_t drive_sectors=0xffffffffffffull; /* its size */
/* Memory behind the backend, for transfers(): Sectors sectors from drive_base. */
enum { Sectors=400 };
static uint8_t drive[Sectors*512];
static int drive_on, change_table;
static uint64_t drive_base;
static void put32(uint32_t at, uint32_t v);
enum { LongTable=0x4000 };

/* Transfer number odd_call (from 0) ends as the case says; every other one succeeds. */
static StockDiskResult backend(StockDiskOp op, uint64_t lba, uint32_t sectors, uint8_t *buf)
{
    (void)lba; (void)buf;
    if (op==StockDiskHasCache) return drive_cache ? StockDiskOk : StockDiskError; /* a question, no command */
    if (op==StockDiskSize) { memcpy(buf,&drive_sectors,sizeof drive_sectors); return StockDiskOk; }
    last_op=op; sectors_moved+=sectors;
    if (change_table && !calls) put32(LongTable+0x94,1); /* region 1 leaves guest memory during the first part */
    if (drive_on) {
        ++calls;
        if (lba<drive_base || lba-drive_base>Sectors || sectors>Sectors-(lba-drive_base)) return StockDiskError;
        uint8_t *at=drive+(size_t)(lba-drive_base)*512;
        if (op==StockDiskWrite) memcpy(at,buf,sectors*512); else memcpy(buf,at,sectors*512);
        return StockDiskOk;
    }
    return calls++==odd_call ? odd_result : StockDiskOk;
}
static void put32(uint32_t at, uint32_t v) { memcpy(guest+at,&v,4); }
/* Command of @p sectors in @p slot with its command table and one data region. */
static void command(unsigned slot, uint32_t table, uint8_t cmd, uint32_t data, uint32_t sectors)
{
    put32(List+slot*32,1u<<16); /* one data region */
    put32(List+slot*32+8,table);
    guest[table]=0x27; guest[table+1]=0x80; guest[table+2]=cmd; guest[table+4]=(uint8_t)(slot+1);
    guest[table+12]=(uint8_t)sectors; guest[table+13]=(uint8_t)(sectors>>8);
    put32(table+0x80,data);
    put32(table+0x80+12,sectors*512-1);
}
static int filled(const uint8_t *p, uint8_t value)
{
    for (unsigned i=0;i<512;++i) if (p[i]!=value) return 0;
    return 1;
}
static Q35LowRam ram;
static Q35PciConfig pci;
static int store(AhciState *a, uint32_t reg, uint32_t value)
{
    return stock_ahci_mmio(a,&pci,backend,&ram,reg,4,0,&value)==1;
}
static uint32_t load(AhciState *a, uint32_t reg)
{
    uint32_t value=0;
    return stock_ahci_mmio(a,&pci,backend,&ram,reg,4,1,&value)==1 ? value : ~0u;
}
/* Two slots in one PxCI write: slot 0 transfers @p sectors0, slot 1 one sector.
 * Transfer number @p at ends with @p result. Slot 0's data is AAh, after its
 * first 64 KiB CCh; slot 1's is BBh. When slot 0 fails, the port must have
 * halted with both slots still issued; the port is then restarted as a driver
 * does it, and slot 1 issued again. */
static int issue_at(unsigned at, StockDiskResult result, uint8_t cmd0, uint32_t sectors0, uint8_t cmd1, AhciState *a)
{
    memset(guest,0,sizeof(guest));
    memset(ahci_bounce,0,sizeof(ahci_bounce));
    memset(a,0,sizeof(*a));
    memset(guest+Data0,0xaa,AHCI_BOUNCE_BYTES);
    memset(guest+Data0+AHCI_BOUNCE_BYTES,0xcc,AHCI_BOUNCE_BYTES);
    memset(guest+Data1,0xbb,512);
    ram.backing_pa=(uint64_t)(UINTN)guest;
    a->pxclb=List;
    command(0,Table0,cmd0,Data0,sectors0); guest[Table0+3]=feature;
    command(1,Table1,cmd1,Data1,1);
    ahci_bounce_owned=FALSE; calls=0; odd_call=at; odd_result=result;
    if (!store(a,0x118,0x11) || load(a,0x118)!=0xc011 || !store(a,0x138,3)) return 0;
    if (a->cmd_fail) {
        /* CR 0, CCS 0, the error in PxTFD and PxIS; a further PxCI write runs nothing. */
        if (a->cmd_count!=1 || load(a,0x138)!=3 || load(a,0x118)!=0x4011 || load(a,0x120)!=0x451 ||
            load(a,0x110)!=1u<<30) return 0;
        if (!store(a,0x138,4) || a->cmd_count!=1 || load(a,0x138)!=7) return 0;
        if (!store(a,0x118,0x10) || load(a,0x138) || !store(a,0x118,0x11) || load(a,0x118)!=0xc011 ||
            !store(a,0x138,2)) return 0;
    }
    /* Slot 1 is the second command: after it the port is idle or halted on it. */
    if (a->cmd_count!=2) return 0;
    return a->last_ok ? !load(a,0x138) : load(a,0x138)==2 && load(a,0x118)==0x4111;
}
/* Two one-sector slots; @p result is how the first transfer ends. */
static int issue(StockDiskResult result, uint8_t cmd0, uint8_t cmd1, AhciState *a)
{
    return issue_at(0,result,cmd0,1,cmd1,a);
}

/* One WRITE DMA EXT in slot 0 whose @p entries data regions of @p sectors each
 * start at Data0 and are @p step bytes apart. The count field holds the low 16
 * bits of the total. */
static int long_write(uint32_t entries, uint32_t sectors, int32_t step, uint32_t first, AhciState *a)
{
    enum { Table=0x4000 }; /* 256 entries end at 5080h */
    memset(a,0,sizeof(*a)); a->pxclb=List;
    command(0,Table,WriteDmaExt,0,entries*sectors);
    put32(List,entries<<16);
    for (uint32_t i=0;i<entries;++i) {
        put32(Table+0x80+i*16,first+(uint32_t)((int32_t)i*step)); put32(Table+0x84+i*16,0);
        put32(Table+0x8c+i*16,sectors*512-1);
    }
    ahci_bounce_owned=FALSE; calls=0; sectors_moved=0; odd_call=~0u;
    return store(a,0x118,0x11) && store(a,0x138,1) && a->cmd_count==1;
}
static int long_commands(AhciState *a)
{
    /* 200 regions of one sector, in falling addresses: two transfers, the
     * second with sectors 128 to 199 in the order of the table. */
    for (unsigned i=0;i<200;++i) memset(guest+Data0+(199-i)*512,(int)i,512);
    CHECK(long_write(200,1,-512,Data0+199*512,a) && !a->cmd_fail && calls==2 && sectors_moved==200);
    for (unsigned k=0;k<72;++k) CHECK(filled(ahci_bounce+k*512,(uint8_t)(128+k)));
    CHECK(guest[List+4]==0x00 && guest[List+5]==0x90 && guest[List+6]==0x01); /* 19000h bytes */
    /* Count 0 is 65536 sectors: 256 regions of 128 KiB, all of them the same memory. */
    CHECK(long_write(256,256,0,Data0,a) && !a->cmd_fail && calls==512 && sectors_moved==65536);
    /* The same count with one region too few is refused before any transfer. */
    CHECK(long_write(256,256,0,Data0,a)); put32(List,255u<<16); calls=0;
    CHECK(store(a,0x138,1) && a->cmd_fail==1 && !calls);
    return 0;
}

/* Byte @p k of the test data: differs between sectors and between 64 KiB parts. */
static uint8_t pattern(uint32_t k) { return (uint8_t)(k*7+(k>>9)*13+(k>>16)*31+1); }
/* One command in slot 0 over regions of @p size bytes, @p step apart, from Data0. */
static int sized(uint8_t cmd, int wide, uint64_t lba, uint32_t sectors, uint32_t size, uint32_t step, AhciState *a)
{
    const uint32_t total=sectors*512, entries=(total+size-1)/size;
    command(0,LongTable,cmd,0,sectors);
    put32(List,entries<<16); put32(List+4,0);
    for (unsigned i=0;i<3;++i) guest[LongTable+4+i]=(uint8_t)(lba>>(8*i));
    guest[LongTable+7]=(uint8_t)(0x40|(wide?0:(lba>>24)&15));
    for (unsigned i=0;i<3;++i) guest[LongTable+8+i]=(uint8_t)(wide?lba>>(24+8*i):0);
    if (!wide) guest[LongTable+13]=0;
    for (uint32_t i=0;i<entries;++i) {
        const uint32_t left=total-i*size;
        put32(LongTable+0x80+i*16,Data0+i*step); put32(LongTable+0x84+i*16,0);
        put32(LongTable+0x8c+i*16,(left<size?left:size)-1);
    }
    memset(a,0,sizeof(*a)); a->pxclb=List; calls=0;
    return store(a,0x118,0x11);
}
/* Written and read back through a drive that is memory: every part at its own
 * address, every byte in the order of the table, nothing beside either. */
static int transfers(AhciState *a)
{
    static const struct { uint8_t write, read; int wide; uint64_t lba; uint32_t sectors; } cases[]={
        {0xca,0xc8,0,0xa345678,256},{0x30,0x20,0,0x5345678,256},{0xca,0xc8,0,0x1000,3}, /* 256 is count 0 */
        {0x35,0x25,1,0x9abc5a345678ull,300},{0x34,0x24,1,0x9abc5a345678ull,300}};
    static const struct { uint32_t size, step; } shapes[]={{1265,1300},{0x20000,0x20000}};
    ahci_bounce_owned=FALSE; drive_on=1;
    for (unsigned c=0;c<sizeof cases/sizeof *cases;++c) for (unsigned s=0;s<2;++s) {
        const uint32_t total=cases[c].sectors*512, size=shapes[s].size, step=shapes[s].step;
        const unsigned parts=(total+65535)/65536;
        drive_base=cases[c].lba;
        memset(drive,0x11,sizeof drive);
        memset(guest+Data0,0xee,Data1-Data0);
        for (uint32_t k=0;k<total;++k) guest[Data0+k/size*step+k%size]=pattern(k);
        CHECK(sized(cases[c].write,cases[c].wide,cases[c].lba,cases[c].sectors,size,step,a) && store(a,0x138,1));
        CHECK(a->last_ok && calls==parts && !memcmp(guest+List+4,&total,4));
        for (uint32_t k=0;k<sizeof drive;++k) CHECK(drive[k]==(k<total?pattern(k):0x11));
        memset(guest+Data0,0xee,Data1-Data0);
        CHECK(sized(cases[c].read,cases[c].wide,cases[c].lba,cases[c].sectors,size,step,a) && store(a,0x138,1));
        CHECK(a->last_ok && calls==parts && !memcmp(guest+List+4,&total,4));
        for (uint32_t at=0;at<Data1-Data0;++at) {
            const uint32_t k=at/step*size+at%step;
            CHECK(guest[Data0+at]==(at%step<size && k<total?pattern(k):0xee));
        }
        CHECK(load(a,0x110)==1 && store(a,0x110,1) && !load(a,0x110)); /* PxIS is cleared by writing ones */
    }
    /* The second region is no guest memory: behind it, in the legacy hole, or
     * with a high half. Nothing reaches the drive. */
    static const uint32_t refused[3][2]={{0x80000000u,0},{0x9ff00u,0},{Data0,1}};
    for (unsigned i=0;i<3;++i) for (unsigned w=0;w<2;++w) {
        CHECK(sized(w?0xca:0xc8,0,drive_base=0x1000,256,0x10000,0x10000,a));
        put32(LongTable+0x90,refused[i][0]); put32(LongTable+0x94,refused[i][1]);
        CHECK(store(a,0x138,1) && a->cmd_fail==1 && !calls);
    }
    /* The table changes between two parts: the first is on the drive, the second is refused. */
    memset(drive,0x11,sizeof drive); memset(guest+Data0,0x22,0x20000);
    CHECK(sized(0xca,0,0x1000,256,0x10000,0x10000,a));
    change_table=1; CHECK(store(a,0x138,1)); change_table=0;
    CHECK(a->cmd_fail==1 && calls==1 && drive[65535]==0x22 && drive[65536]==0x11);
    drive_on=0;
    /* An HBA reset ends the halt and enables the cache again. */
    a->cache_off=1;
    CHECK(a->halted && store(a,0x04,1) && !a->halted && !a->cache_off);
    return 0;
}

/* Word @p i of the IDENTIFY data that slot 1 wrote. */
static unsigned word(unsigned i) { return guest[Data1+2*i]|(unsigned)guest[Data1+2*i+1]<<8; }
/* One more command in slot 0 of the running port; transfer @p at of it fails. */
static int next(uint8_t cmd, uint8_t subcommand, unsigned at, AhciState *a)
{
    command(0,Table0,cmd,Data0,1); guest[Table0+3]=subcommand;
    calls=0; odd_call=at; odd_result=StockDiskError;
    return store(a,0x138,1);
}
static int write_cache(AhciState *a)
{
    /* The words are valid, and the cache is reported when the drive has one. */
    drive_cache=0; feature=0;
    CHECK(issue(StockDiskOk,ReadDmaExt,Identify,a) && word(82)==0x4008 && word(85)==0x4008);
    drive_cache=1;
    CHECK(issue(StockDiskOk,ReadDmaExt,Identify,a) && word(82)==0x4028 && word(85)==0x4028);
    CHECK(word(83)==0x7400 && !word(84) && word(86)==0x3400 && word(87)==0x4000);
    CHECK(word(53)==3 && word(69)==0x40 && !word(59)); /* no MULTIPLE commands, and word 69 is valid */
    for (unsigned i=65;i<69;++i) CHECK(word(i)==0x78);
    CHECK(next(WriteDmaExt,0,~0u,a) && calls==1 && last_op==StockDiskWrite);
    /* Disabled by the guest: still supported, not enabled, and a write is
     * flushed before it completes. A read is not. */
    feature=0x82;
    CHECK(issue(StockDiskOk,SetFeatures,Identify,a) && word(82)==0x4028 && word(85)==0x4008);
    CHECK(next(WriteDmaExt,0,~0u,a) && calls==2 && last_op==StockDiskFlush && !a->cmd_fail);
    CHECK(next(ReadDmaExt,0,~0u,a) && calls==1 && last_op==StockDiskRead);
    CHECK(next(SetFeatures,0x02,~0u,a) && !calls);
    CHECK(next(WriteDmaExt,0,~0u,a) && calls==1 && !a->cmd_fail);
    CHECK(next(SetFeatures,0x82,~0u,a) && calls==1);
    CHECK(next(WriteDmaExt,0,1,a) && calls==2 && a->cmd_fail==1); /* the flush after the write fails */
    /* NOP, which word 82 reports, always ends with an error. */
    feature=0;
    CHECK(issue(StockDiskOk,0x00,Identify,a) && !calls && a->cmd_fail==1);
    drive_cache=0;
    return 0;
}

/* The device's Register FIS at the end of a command, at PxFB + 40h: status and
 * error as in PxTFD, and the address. Only while PxCMD.FRE is set, and only
 * into guest memory. */
enum { Fis=0x800 };
static int fis_is(uint8_t status, uint8_t error, uint64_t lba, uint8_t device, uint8_t count)
{
    const uint8_t want[20]={0x34,0x40,status,error,(uint8_t)lba,(uint8_t)(lba>>8),(uint8_t)(lba>>16),device,
                            (uint8_t)(lba>>24),(uint8_t)(lba>>32),(uint8_t)(lba>>40),0,count};
    return !memcmp(guest+Fis+0x40,want,sizeof want);
}
static int answers(AhciState *a)
{
    ahci_bounce_owned=FALSE; odd_call=0; odd_result=StockDiskError;
    CHECK(sized(WriteDmaExt,1,0x9abc5a345678ull,1,512,512,a) && store(a,0x108,Fis|0x7f)); /* bits 7:0 are no address */
    memset(guest+Fis,0xee,0x100);
    CHECK(store(a,0x138,1) && load(a,0x120)==0x451 && fis_is(0x51,4,0x9abc5a345678ull,0x40,0));
    for (unsigned i=0;i<0x100;++i) CHECK((i>=0x40 && i<0x54) || guest[Fis+i]==0xee);
    CHECK(sized(0xca,0,0xa345678,1,512,512,a) && store(a,0x108,Fis) && store(a,0x138,1) && a->cmd_fail==1);
    CHECK(fis_is(0x51,4,0x345678,0x4a,0));
    CHECK(sized(0x00,0,0x5000102,7,4096,4096,a) && store(a,0x108,Fis) && store(a,0x138,1)); /* NOP */
    CHECK(a->cmd_fail==1 && calls==0 && fis_is(0x51,4,0x102,0x45,7));
    /* An unreadable sector is UNCORRECTABLE ERROR and not ABORT. */
    odd_result=StockDiskUnread;
    CHECK(sized(ReadDmaExt,1,0x1000,1,512,512,a) && store(a,0x108,Fis) && store(a,0x138,1));
    CHECK(a->cmd_fail==1 && a->halted && !ahci_bounce_owned && load(a,0x120)==0x4051 && fis_is(0x51,0x40,0x1000,0x40,0));
    odd_call=~0u;
    CHECK(sized(ReadDmaExt,1,0x1000,1,512,512,a) && store(a,0x108,Fis) && store(a,0x138,1));
    CHECK(load(a,0x120)==0x50 && guest[Fis+0x42]==0x50 && !guest[Fis+0x43]);
    /* An HBA reset leaves both addresses of the port: a command works after it
     * without a new PxCLB and PxFB, and nothing is written at address 40h. */
    CHECK(store(a,0x104,3) && store(a,0x10c,5) && store(a,0x04,1) && load(a,0x100)==List && load(a,0x104)==3 &&
          load(a,0x108)==Fis && load(a,0x10c)==5 && !load(a,0x118) && !load(a,0x110));
    memset(guest+Fis,0xee,0x100); memset(guest,0xee,0x100);
    CHECK(store(a,0x104,0) && store(a,0x10c,0) && store(a,0x118,0x11) && store(a,0x138,1) && a->last_ok);
    CHECK(guest[Fis+0x40]==0x34 && guest[0x40]==0xee);
    /* Not received: FRE clear, or an area that is no guest memory. */
    memset(guest+Fis,0xee,0x100);
    CHECK(sized(0x00,0,0,1,512,512,a) && store(a,0x108,Fis) && store(a,0x118,1) && store(a,0x138,1));
    CHECK(a->cmd_fail==1 && load(a,0x120)==0x451 && guest[Fis+0x40]==0xee);
    CHECK(sized(0x00,0,0,1,512,512,a) && store(a,0x108,Fis) && store(a,0x10c,1) && store(a,0x138,1));
    CHECK(a->cmd_fail==1 && load(a,0x120)==0x451 && guest[Fis+0x40]==0xee);
    /* Nor into the legacy hole, behind guest memory, or into a device. */
    static const uint32_t outside[3]={0xa0000,0x80000000u,0xfee00000u};
    for (unsigned i=0;i<3;++i) {
        memset(guest+0xa0000,0xee,0x100);
        CHECK(sized(0x00,0,0,1,512,512,a) && store(a,0x108,outside[i]) && store(a,0x138,1));
        CHECK(a->cmd_fail==1 && load(a,0x120)==0x451 && guest[0xa0040]==0xee);
    }
    /* Two commands of one PxCI store: the area holds the answer of the last. */
    CHECK(sized(0xe5,0,0,1,512,512,a) && store(a,0x108,Fis)); put32(List,0);
    command(1,Table1,0x90,Data1,1);
    CHECK(store(a,0x138,3) && a->cmd_count==2 && fis_is(0x50,1,1,0x40,1));
    return 0;
}

/* IDENTIFY reports the drive's size, and a transfer that does not lie on the
 * disk as a whole is ID NOT FOUND without a call of the backend. */
static int disk_size(AhciState *a)
{
    static const struct { uint64_t drive, all; uint32_t narrow; } sizes[]={
        {0x7800000,0x7800000,0x7800000},{0x2800000,0x2800000,0x2800000},{0x10000005,0x10000005,0xfffffff},
        {0x123456789abcull,0x123456789abcull,0xfffffff},{0x1000000000005ull,0xffffffffffffull,0xfffffff},{0,0,0}};
    for (unsigned i=0;i<sizeof sizes/sizeof *sizes;++i) {
        drive_sectors=sizes[i].drive;
        CHECK(issue(StockDiskOk,FlushCache,Identify,a) && !a->cmd_fail);
        CHECK((word(60)|(uint32_t)word(61)<<16)==sizes[i].narrow);
        CHECK((word(100)|(uint64_t)word(101)<<16|(uint64_t)word(102)<<32|(uint64_t)word(103)<<48)==sizes[i].all);
    }
    static const struct { uint8_t cmd; int wide; } commands[]={{0x25,1},{0x35,1},{0x3d,1},{0x60,1},{0x61,1},{0x24,1},{0x34,1},
        {0x42,1},{0x40,0},{0xc8,0},{0xca,0},{0x20,0},{0x30,0}};
    static const struct { uint64_t size, lba; uint32_t sectors; int fits; } ranges[]={
        {1000,999,1,1},{1000,998,2,1},{1000,1000,1,0},{1000,999,2,0},{1000,5000,1,0},{200,0,200,1},{199,0,200,0},{200,1,200,0},{0,0,1,0}};
    ahci_bounce_owned=FALSE; odd_call=~0u;
    for (unsigned c=0;c<sizeof commands/sizeof *commands;++c) for (unsigned r=0;r<sizeof ranges/sizeof *ranges;++r) {
        drive_sectors=ranges[r].size;
        CHECK(sized(commands[c].cmd,commands[c].wide,ranges[r].lba,ranges[r].sectors,0x20000,0x20000,a) && store(a,0x108,Fis));
        guest[LongTable+3]=(uint8_t)ranges[r].sectors; guest[LongTable+11]=0; /* where 60h and 61h have the count */
        CHECK(store(a,0x138,1) && a->cmd_fail==(ranges[r].fits?0u:1u));
        if (ranges[r].fits) CHECK(calls && load(a,0x120)==0x50);
        else CHECK(!calls && load(a,0x120)==0x1051 && fis_is(0x51,0x10,ranges[r].lba,0x40,0));
        guest[LongTable+3]=0;
    }
    /* Addresses above 32 bits, whose low half would lie on a small disk. */
    for (unsigned large=0;large<2;++large) {
        drive_sectors=large?0x100000001ull:1000;
        CHECK(sized(0x35,1,0x100000000ull,1,512,512,a) && store(a,0x138,1) && a->cmd_fail==(large?0u:1u) && calls==large);
    }
    /* The highest address with the count 0, 65536 sectors. */
    drive_sectors=~0ull;
    CHECK(sized(0x42,1,0xffffffffffffull,0x10000,0x2000000,0,a) && store(a,0x138,1) && a->cmd_fail==1 && !calls);
    drive_sectors=0xffffffffffffull;
    return 0;
}

/* A command issued while the port is stopped does not run, then or later. */
static int stopped_port(AhciState *a)
{
    ahci_bounce_owned=FALSE; odd_call=~0u;
    CHECK(sized(WriteDmaExt,1,0x1000,1,512,512,a) && store(a,0x118,0x10));
    CHECK(store(a,0x138,1) && !calls && !a->cmd_count && !load(a,0x138) && !load(a,0x110));
    CHECK(store(a,0x118,0x11) && !calls && !a->cmd_count && !load(a,0x138));
    CHECK(store(a,0x138,1) && calls==1 && a->last_ok);
    return 0;
}

/* A software reset: two FISes with the C bit clear, SRST set and then clear. It
 * is no command, whatever the command byte holds, and the port goes on. */
static int software_reset(AhciState *a)
{
    static const uint8_t left[3]={0x00,WriteDmaExt,FlushCache};
    ahci_bounce_owned=FALSE; odd_call=~0u;
    for (unsigned i=0;i<3;++i) {
        CHECK(sized(left[i],1,0x1000,1,512,512,a) && store(a,0x108,Fis)); a->cache_off=1;
        command(1,Table1,left[i],Data1,1);
        guest[LongTable+1]=guest[Table1+1]=0; guest[LongTable+15]=4;
        CHECK(store(a,0x138,3) && !calls && a->cmd_count==2 && !a->cmd_fail && !a->halted && !load(a,0x138));
        CHECK(load(a,0x110)==1 && load(a,0x120)==0x150 && fis_is(0x50,1,1,0x40,1) && a->cache_off);
        guest[LongTable+1]=0x80; /* the same FIS as a command */
        CHECK(store(a,0x138,1) && a->cmd_fail==(left[i]?0u:1u) && calls==(left[i]==WriteDmaExt?2u:left[i]?1u:0u));
    }
    return 0;
}

/* The commands that every disk with these IDENTIFY words has to serve. */
static int claimed(AhciState *a)
{
    /* CHECK POWER MODE, EXECUTE DEVICE DIAGNOSTIC, IDLE, IDLE IMMEDIATE: no
     * command for the drive, and the first two have a result. */
    static const struct { uint8_t cmd, error, count, lba; } plain[4]={{0xe5,0,0xff,0},{0x90,1,1,1},{0xe3,0,0,0},{0xe1,0,0,0}};
    ahci_bounce_owned=FALSE; odd_call=0; odd_result=StockDiskError;
    for (unsigned i=0;i<4;++i) {
        CHECK(sized(plain[i].cmd,0,0,1,512,512,a) && store(a,0x108,Fis)); put32(List,0);
        CHECK(store(a,0x138,1) && a->last_ok && !calls && !load(a,0x138));
        CHECK(fis_is(0x50,plain[i].error,plain[i].lba,0x40,plain[i].count) && load(a,0x120)==(0x50u|(uint32_t)plain[i].error<<8));
    }
    /* READ VERIFY without a table: every sector is read, none reaches the guest.
     * The range lies at the start and then at the end of the drive. */
    memset(guest+Data0,0xee,Data1-Data0);
    for (unsigned w=0;w<2;++w) for (unsigned end=0;end<2;++end) {
        const uint64_t lba=w?0x9abc5a345678ull:0xa345678; const uint32_t sectors=w?300:256;
        drive_on=1; drive_base=end?lba+sectors-Sectors:lba;
        CHECK(sized(w?0x42:0x40,(int)w,lba,sectors,0x20000,0x20000,a)); put32(List,0); sectors_moved=0;
        CHECK(store(a,0x138,1) && a->last_ok && calls==(w?3u:2u) && last_op==StockDiskRead && sectors_moved==sectors);
        for (uint32_t at=0;at<Data1-Data0;++at) CHECK(guest[Data0+at]==0xee);
        drive_on=0; odd_call=1;
        CHECK(sized(w?0x42:0x40,(int)w,lba,sectors,0x20000,0x20000,a)); put32(List,0);
        CHECK(store(a,0x138,1) && a->cmd_fail==1 && calls==2);
    }
    /* WRITE DMA FUA EXT: the write, then one flush, whose error is the guest's.
     * With the cache off it is still one flush. */
    for (unsigned off=0;off<2;++off) for (unsigned at=0;at<3;++at) {
        CHECK(sized(0x3d,1,0,1,512,512,a)); a->cache_off=off; odd_call=at;
        CHECK(store(a,0x138,1) && calls==(at?2u:1u) && last_op==(at?StockDiskFlush:StockDiskWrite) && a->cmd_fail==(at<2?1u:0u));
    }
    return 0;
}

/* A second command fails while the driver's handler is at work on the first:
 * it clears PxIS, restarts the port, issues the second, and only then clears
 * IS. The interrupt of the second must be left. */
static int second_failure(AhciState *a)
{
    for (unsigned enabled=0;enabled<2;++enabled) {
        CHECK(sized(ReadDmaExt,1,0,1,512,512,a) && store(a,0x114,enabled?1u<<30:0));
        command(1,Table1,0x00,Data1,1); /* NOP: fails without the drive */
        guest[LongTable+2]=0x00;
        CHECK(store(a,0x138,1) && a->cmd_fail==1 && load(a,0x08)==enabled);
        CHECK(store(a,0x110,1u<<30) && store(a,0x118,0x10) && store(a,0x118,0x11));
        CHECK(store(a,0x138,2) && a->cmd_fail==2 && load(a,0x110)==1u<<30);
        CHECK(store(a,0x08,1) && load(a,0x08)==enabled);
        CHECK(store(a,0x110,1u<<30) && store(a,0x08,1) && !load(a,0x08));
    }
    /* A cause that is pending when the driver enables it sets IS at once, and
     * one that is not enabled does not. */
    CHECK(sized(0x00,0,0,1,512,512,a) && store(a,0x138,1) && a->cmd_fail==1 && !load(a,0x08));
    CHECK(store(a,0x114,1) && !load(a,0x08) && store(a,0x114,1u<<30) && load(a,0x08)==1);
    return 0;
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
    /* A write of 256 sectors is two transfers. The second one is lost: the
     * buffer keeps that chunk, and the next slot does not run. */
    CHECK(issue_at(1,StockDiskLost,WriteDmaExt,256,WriteDmaExt,&a));
    CHECK(calls==2 && a.cmd_fail==2 && ahci_bounce_owned && filled(ahci_bounce,0xcc));
    /* The commands that must empty the drive's write cache reach the backend
     * as a flush, and how it ends is what the guest is told. Slot 1 is an
     * IDENTIFY, which needs no backend. */
    static const uint8_t flushes[6]={FlushCache,FlushCacheExt,StandbyImmediate,SetFeatures,Standby,Sleep};
    for (unsigned i=0;i<6;++i) {
        feature=flushes[i]==SetFeatures?0x82:0;
        CHECK(issue(StockDiskOk,flushes[i],Identify,&a));
        CHECK(calls==1 && last_op==StockDiskFlush && !a.cmd_fail && !(a.pxis&(1u<<30)));
        CHECK(issue(StockDiskError,flushes[i],Identify,&a));
        CHECK(calls==1 && a.cmd_fail==1 && (a.pxis&(1u<<30)));
        CHECK(issue(StockDiskLost,flushes[i],Identify,&a));
        CHECK(calls==1 && a.cmd_fail==1 && (a.pxis&(1u<<30)));
    }
    feature=0x02; /* enable the write cache: nothing to flush */
    CHECK(issue(StockDiskOk,SetFeatures,Identify,&a) && !calls && !a.cmd_fail);
    feature=0;
    if (long_commands(&a) || transfers(&a) || write_cache(&a) || second_failure(&a) || answers(&a) ||
        claimed(&a) || software_reset(&a) || disk_size(&a) || stopped_port(&a)) return 1;
    puts("PASS stock_ahci_lost: the bounce buffer is left alone after a lost transfer, and a flush ends as the drive's did");
    return 0;
}
