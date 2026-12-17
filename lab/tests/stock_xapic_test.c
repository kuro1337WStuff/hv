/** @file Host control for the single-BSP stock timer. No APIC passthrough or SVM. */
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
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
static uint64_t ns;
static uint64_t elapsed(void *ctx) { (void)ctx; return ns; }
static int put(StockPeiPorts *b, unsigned r, uint32_t v)
{ return stock_pei_mmio(b,STOCK_APIC_BASE+r,4,0,&v); }
static int get(StockPeiPorts *b, unsigned r, uint32_t expected)
{ uint32_t v=~expected; return stock_pei_mmio(b,STOCK_APIC_BASE+r,4,1,&v) && v==expected; }

int main(void)
{
    Q35LowRam ram={0}; StockPeiPorts b=STOCK_PEI_COLD(&ram);
    StockXapic *a=&b.apic; uint32_t guard=0xbaddecaf;
    CHECK(!get(&b,0xf0,0xff) && q35_low_ram_bind(&ram,0x200000,Q35_LOW_DRAM_BYTES));
    CHECK(!get(&b,0xf0,0xff)); b.elapsed_ns=elapsed;
    CHECK(get(&b,0xf0,0xff) && get(&b,0x320,0x10000) && get(&b,0x380,0));
    /* Stock SEC: enable, periodic vector 5, max count, then mask. */
    CHECK(put(&b,0xf0,0x1ff) && put(&b,0x320,0x20005) && put(&b,0x380,UINT32_MAX));
    CHECK(stock_apic_deadline(a)==UINT64_C(8589934590));
    ns=100; CHECK(get(&b,0x390,UINT32_MAX-50) && put(&b,0x320,0x30005));
    ns=UINT64_C(8589934592); CHECK(get(&b,0x390,UINT32_MAX-1));
    CHECK(!stock_apic_pending(a) && !stock_apic_deadline(a) && put(&b,0x280,0) && get(&b,0x280,0));
    /* Force an unmasked expired illegal vector: error, never CPU #BR. */
    CHECK(put(&b,0x320,0x20005) && put(&b,0x380,1)); ns+=2;
    CHECK(put(&b,0x280,0) && get(&b,0x280,0x20) && !stock_apic_pending(a));
    CHECK(put(&b,0x280,0) && get(&b,0x280,0));
    /* Legal periodic timer: halt interval and many missed periods produce
     * one pending edge. Peeking/blocked acceptance must not acknowledge. */
    CHECK(put(&b,0x380,0) && put(&b,0x3e0,0xb) && put(&b,0x320,0x20042));
    CHECK(put(&b,0x380,10) && stock_apic_deadline(a)==ns+10); ns+=9;
    CHECK(get(&b,0x390,1) && !stock_apic_pending(a)); ns+=91;
    CHECK(get(&b,0x390,10) && get(&b,0x220,4) && !stock_apic_accept(a,0x43));
    CHECK(put(&b,0x80,0x40) && !stock_apic_pending(a) && !stock_apic_accept(a,0x42));
    CHECK(put(&b,0x80,0x30) && stock_apic_pending(a)==0x42 && stock_apic_accept(a,0x42));
    CHECK(get(&b,0x120,4) && get(&b,0x220,0)); ns+=10;
    CHECK(get(&b,0x220,4) && !stock_apic_pending(a));
    CHECK(put(&b,0xb0,0) && get(&b,0x120,0) && stock_apic_pending(a)==0x42);
    CHECK(stock_apic_accept(a,0x42) && put(&b,0xb0,0) && !stock_apic_pending(a));
    CHECK(!put(&b,0x3e0,0) && !put(&b,0x320,0x42) && !put(&b,0x390,0));
    CHECK(put(&b,0x380,0) && put(&b,0x320,0x55) && put(&b,0x380,3));
    ns+=3; CHECK(get(&b,0x390,0) && stock_apic_accept(a,0x55) && put(&b,0xb0,0));
    ns+=30; CHECK(get(&b,0x390,0) && !stock_apic_pending(a) && !stock_apic_deadline(a));
    CHECK(!stock_pei_mmio(&b,STOCK_APIC_BASE+0x321,4,1,&guard) && guard==0xbaddecaf);
    CHECK(!stock_pei_mmio(&b,STOCK_APIC_BASE+0x320,8,1,&guard) && guard==0xbaddecaf);
    CHECK(!stock_pei_mmio(&b,STOCK_APIC_BASE+4096+0x320,4,1,&guard));
    --ns; CHECK(!put(&b,0x380,2)); ++ns; CHECK(get(&b,0x380,3));
    ns=UINT64_MAX-2; CHECK(put(&b,0x380,3) && !stock_apic_deadline(a));
    puts("stock xAPIC: SEC mask sequence, elapsed count, vector refusal, priority, IRR/ISR and EOI; no vCPU entry");
    return 0;
}
