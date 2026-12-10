/** @file Host-only Q35 discovery-port checks; no guest instruction execution. */
#include <stdio.h>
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

/* A checked two-byte host destination, not an L2 memory translation. */
typedef struct { uint8_t bytes[2]; unsigned committed, writable; } ByteSink;
static int receive(void *context, uint8_t byte)
{
    ByteSink *sink=context;
    if (sink->committed>=sink->writable) return 0;
    sink->bytes[sink->committed++]=byte;
    return 1;
}

int main(void)
{
    Q35LowRam ram_a={0}, ram_b={0};
    StockPeiPorts a=STOCK_PEI_COLD(&ram_a), b=STOCK_PEI_COLD(&ram_b);
    uint32_t untouched=0xcafef00d;
    CHECK(!stock_pei_port(&a,0xcd8,4,1,&untouched) && untouched==0xcafef00d);
    CHECK(q35_low_ram_bind(&ram_a,0x200000,Q35_LOW_DRAM_BYTES));
    CHECK(q35_low_ram_bind(&ram_b,UINT64_C(0x100000000),Q35_LOW_DRAM_BYTES));
    uint32_t control=0;
    CHECK(stock_pei_port(&a,0x92,1,1,&control) && control==2);
    CHECK(out(&a,0x92,1,control|2) && out(&a,0x92,1,0xffffff02u));
    CHECK(!out(&a,0x92,1,0) && !out(&a,0x92,1,3) && !out(&a,0x92,1,0x82));
    CHECK(!out(&a,0x92,2,2) && !stock_pei_port(&a,0x92,2,1,&untouched));
    CHECK(untouched==0xcafef00d && read_eq(&a,0x92,1,2));
    /* Run SEC's two OUT8s from fresh state. Each device, and each board,
     * retains its own mask; wide transactions may not spill to a neighbor. */
    CHECK(read_eq(&a,0x21,1,0) && read_eq(&a,0xa1,1,0));
    CHECK(out(&a,0x21,1,0xff) && read_eq(&a,0xa1,1,0));
    CHECK(out(&a,0xa1,1,0xff) && read_eq(&a,0x21,1,0xff) && read_eq(&a,0xa1,1,0xff));
    CHECK(read_eq(&b,0x21,1,0) && read_eq(&b,0xa1,1,0));
    CHECK(!out(&a,0x21,2,0) && !out(&a,0xa0,1,0x11));
    CHECK(!stock_pei_port(&a,0xa1,2,1,&untouched) && untouched==0xcafef00d);
    CHECK(read_eq(&a,0x21,1,0xff) && read_eq(&a,0xa1,1,0xff));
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
    CHECK(out(&a,0xcf8,4,0x80001000) && read_eq(&a,0xcf8,4,0x80001000));
    CHECK(!stock_pei_port(&a,0xcfc,4,1,&untouched) && untouched==0xcafef00d);
    CHECK(out(&a,0xcf8,4,0x8000f844) && out(&a,0xcfc,1,0));
    CHECK(!stock_pei_port(&a,0x608,4,1,&untouched) && untouched==0xcafef00d);
    CHECK(out(&b,0xcf8,4,0x8000f840) && read_eq(&b,0xcfc,4,1));

    /* PlatformMiscInitialization enables the 16 KiB ICH9 RCRB before
     * PciExBarInitialization enables 256 MiB of Q35 ECAM. Neither MMIO
     * range has a provider: do not retire either enable as a config latch. */
    CHECK(out(&a,0xcf8,4,0x8000f8f0) && !out(&a,0xcfc,4,0xfed1c001));
    CHECK(read_eq(&a,0xcf8,4,0x8000f8f0));
    CHECK(!stock_pei_mmio(&a,0xfed1c000,4,1,&untouched) && untouched==0xcafef00d);
    CHECK(out(&a,0xcf8,4,0x80000060) && !out(&a,0xcfc,4,0xe0000001));
    CHECK(!stock_pei_mmio(&a,0xe0000000,4,1,&untouched) && untouched==0xcafef00d);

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

    CHECK(out(&a,0x510,2,0x19));
    for (unsigned i=0;i<4;++i) CHECK(read_eq(&a,0x511,1,0));
    CHECK(out(&a,0x510,2,0xffff) && read_eq(&a,0x511,1,0));
    CHECK(out(&a,0x70,1,0x35) && read_eq(&a,0x71,1,0x7f));
    CHECK(!out(&a,0x71,1,0x00) && read_eq(&a,0x71,1,0x7f));
    CHECK(!q35_low_ram_bind(&ram_a,0,Q35_LOW_DRAM_BYTES));
    CHECK(!stock_pei_port(&a,0x71,1,1,&untouched) && untouched==0xcafef00d);
    CHECK(!stock_fw_cfg_input(&a,receive,&sink));
    CHECK(out(&b,0x510,2,0) && read_eq(&b,0x511,1,'Q'));
    puts("stock PEI ports: fw_cfg signature, PIO revision, one BSP, empty directory; no hotplug or DMA");
    return 0;
}
