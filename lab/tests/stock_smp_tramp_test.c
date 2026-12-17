/** @file Host control for the AP start-code builder: argument gates and
 * patched fields. Writes build/stock_smp_tramp.bin (the patched page for
 * fixed arguments) for lab/tests/stock_smp_tramp_disasm_test.py, which
 * disassembles it. Nothing is executed. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_smp_tramp.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
static uint32_t g32(const uint8_t *p, unsigned o) { return p[o]|(uint32_t)p[o+1]<<8|(uint32_t)p[o+2]<<16|(uint32_t)p[o+3]<<24; }

int main(void)
{
    static uint8_t page[4096], blank[4096];
    const StockSmpTrampArgs good={0x9f000,0x7fe01000,0x000406e0,0x80010033,0xd01,UINT64_C(0x000000007e123450)};
    StockSmpTrampArgs a;
    memset(page,0xcc,sizeof page); memset(blank,0xcc,sizeof blank);
    /* Wrong inputs: refused, page untouched. */
    a=good; a.base=0x9f800;  CHECK(!stock_smp_tramp_build(page,&a));  /* not page aligned */
    a=good; a.base=0;        CHECK(!stock_smp_tramp_build(page,&a));  /* vector 0 */
    a=good; a.base=0x100000; CHECK(!stock_smp_tramp_build(page,&a));  /* above real-mode reach */
    a=good; a.cr3=UINT64_C(0x100000000); CHECK(!stock_smp_tramp_build(page,&a));
    a=good; a.cr4&=~0x20ull; CHECK(!stock_smp_tramp_build(page,&a));  /* no PAE */
    a=good; a.cr0&=~0x80000000ull; CHECK(!stock_smp_tramp_build(page,&a));
    a=good; a.cr0&=~1ull;    CHECK(!stock_smp_tramp_build(page,&a));
    a=good; a.efer&=~0x100ull; CHECK(!stock_smp_tramp_build(page,&a)); /* no LME */
    a=good; a.entry=0;       CHECK(!stock_smp_tramp_build(page,&a));
    a=good; a.entry=UINT64_C(0x0000800000000000); CHECK(!stock_smp_tramp_build(page,&a)); /* non-canonical */
    a=good; a.cr4|=0x20000; a.cr3|=5; CHECK(!stock_smp_tramp_build(page,&a));   /* PCIDE with PCID 5: CR4 copy would #GP */
    CHECK(!stock_smp_tramp_build(0,&good) && !stock_smp_tramp_build(page,0) && !memcmp(page,blank,sizeof page));
    CHECK(stock_smp_tramp_vector(0x9f000)==0x9f && stock_smp_tramp_vector(0x1000)==1 && stock_smp_tramp_vector(0xff000)==0xff &&
          !stock_smp_tramp_vector(0xfff) && !stock_smp_tramp_vector(0x100000) && !stock_smp_tramp_vector(0x9f001));

    CHECK(stock_smp_tramp_build(page,&good) && page[StockTrampBytes]==0xcc);
    CHECK(g32(page,StockTrampJmp32)==0x9f000+StockTrampPm32 && g32(page,StockTrampJmp64)==0x9f000+StockTrampLm64);
    CHECK(g32(page,StockTrampGdtBase)==0x9f000+StockTrampGdt && page[StockTrampGdtr]==0x1f && page[StockTrampGdtr+1]==0);
    CHECK(g32(page,StockTrampCr3)==0x7fe01000 && g32(page,StockTrampCr0)==0x80010033);
    CHECK(g32(page,StockTrampCr4)==0x6e0);              /* OSXSAVE (bit 18) not set before long mode */
    CHECK(g32(page,StockTrampEfer)==0x901);             /* LME|NXE|SCE; LMA (bit 10) never written */
    CHECK(g32(page,StockTrampEntry)==0x7e123450 && g32(page,StockTrampEntry+4)==0);
    /* Either half of that condition alone is encodable: PCIDE with PCID 0
     * (PCIDE itself is never written here), and CR3 flag bits without PCIDE. */
    a=good; a.cr4|=0x20000; CHECK(stock_smp_tramp_build(page,&a) && g32(page,StockTrampCr4)==0x6e0 && g32(page,StockTrampCr3)==0x7fe01000);
    a=good; a.cr3|=0x18; CHECK(stock_smp_tramp_build(page,&a) && g32(page,StockTrampCr3)==0x7fe01018);
    a=good; a.entry=UINT64_C(0xffff80007e123450); a.efer=0x100;
    CHECK(stock_smp_tramp_build(page,&a) && g32(page,StockTrampEntry+4)==0xffff8000u && g32(page,StockTrampEfer)==0x100);
    /* Every byte that is not a patch field equals the template. */
    CHECK(stock_smp_tramp_build(page,&good));
    static const unsigned char field[][2]={{StockTrampJmp32,4},{StockTrampCr4,4},{StockTrampCr3,4},{StockTrampEfer,4},
        {StockTrampCr0,4},{StockTrampJmp64,4},{StockTrampGdtBase,4},{StockTrampEntry,8}};
    for (unsigned i=0;i<StockTrampBytes;++i) {
        int patched=0;
        for (unsigned f=0;f<sizeof field/sizeof field[0];++f) if (i>=field[f][0] && i<(unsigned)field[f][0]+field[f][1]) patched=1;
        CHECK(patched || page[i]==stock_smp_tramp_code[i]);
        CHECK(!patched || stock_smp_tramp_code[i]==0);
    }
    FILE *f=fopen("build/stock_smp_tramp.bin","wb");
    CHECK(f && fwrite(page,1,StockTrampBytes,f)==StockTrampBytes && !fclose(f));
    puts("stock SMP AP start code: 12 argument gates, 8 patch fields, template intact; wrote build/stock_smp_tramp.bin: PASS");
    return 0;
}
