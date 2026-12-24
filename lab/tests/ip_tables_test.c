/* Host test of firmware/ip_tables.h: GDT, TSS, IDT and the host page tables,
 * read back by decoders written here from AMD APM vol. 2 (24593 Rev. 3.46),
 * physical pp. 561-566 (descriptors and gates), 609 (PTE) and 842 (TSS). The pool
 * lies at a physical address that is not its pointer.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_tables_test.c */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_tables.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n",__LINE__,#e); return 1; } } while (0)

static int is(const char *got, const char *want) { return got && !strcmp(got,want); }

static int check_gdt(void)
{
    const uint64_t tss=UINT64_C(0xffff8123a9bcdef0);
    uint64_t gdt[IpGdtBytes/8+1];
    memset(gdt,0xcc,sizeof gdt);
    ip_gdt_build(gdt,tss);
    CHECK(gdt[IpGdtBytes/8]==UINT64_C(0xcccccccccccccccc));
    CHECK(gdt[0]==0);
    const uint64_t data=gdt[IpSelData/8], code=gdt[IpSelCode/8], low=gdt[IpSelTss/8], high=gdt[IpSelTss/8+1];
    /* present, DPL 0, S = 1, data, writable, accessed */
    CHECK((data>>40&0xff)==0x93);
    /* present, DPL 0, S = 1, code, readable, accessed; L = 1, D = 0 */
    CHECK((code>>40&0xff)==0x9b && (code>>53&1)==1 && (code>>54&1)==0);
    /* present, DPL 0, S = 0, type 9; byte limit 67h; the 64-bit base */
    CHECK((low>>40&0xff)==0x89 && (low&0xffff)==0x67 && (low>>48&0xff)==0);
    CHECK(((low>>16&0xffffff)|(low>>56)<<24|high<<32)==tss && high>>32==0);
    return 0;
}

static int check_tss(void)
{
    const uint64_t top[IpIstCount]={UINT64_C(0x1122334455667780),UINT64_C(0x99aabbccddeeff00),UINT64_C(0x0102030405060710)};
    uint8_t tss[IpTssBytes+16], want[IpTssBytes+16];
    memset(tss,0xcc,sizeof tss);
    memset(want,0,IpTssBytes); memset(want+IpTssBytes,0xcc,16);
    memcpy(want+0x24,&top[0],8); memcpy(want+0x2c,&top[1],8); memcpy(want+0x34,&top[2],8);
    want[0x66]=0x68;
    ip_tss_build(tss,top);
    CHECK(!memcmp(tss,want,sizeof tss));
    return 0;
}

static int check_idt(void)
{
    static uint64_t idt[IpIdtBytes/8+1];
    const uint64_t first=UINT64_C(0x123487fffff0);
    idt[IpIdtBytes/8]=0x55;
    ip_idt_build(idt,first,16);
    CHECK(idt[IpIdtBytes/8]==0x55);
    for (unsigned v=0;v<256;++v) {
        const uint64_t a=idt[2*v], b=idt[2*v+1];
        CHECK(((a&0xffff)|(a>>48)<<16|b<<32)==first+16*v && b>>32==0);
        CHECK((a>>16&0xffff)==IpSelCode);
        CHECK((a>>40&0xff)==0x8e); /* present, DPL 0, interrupt gate */
        CHECK((a>>32&0xff)==(v==2?1u:v==8?2u:v==18?3u:0u));
    }
    /* One gate replaced, in another code segment; its neighbours stay. */
    const uint64_t before[2]={idt[25],idt[28]};
    ip_idt_gate(idt,13,UINT64_C(0x0000456789abcdef),0x38,0);
    CHECK(idt[26]==UINT64_C(0x89ab8e000038cdef) && idt[27]==0x4567 && idt[25]==before[0] && idt[28]==before[1]);
    return 0;
}

static void pointer(uint8_t *to, uint16_t limit, uint64_t base) { memcpy(to,&limit,2); memcpy(to+2,&base,8); }
static int check_gate(void)
{
    enum { Block=0x100000, Size=0x10000 };
    uint8_t gdtr[10], idtr[10];
    pointer(gdtr,0x2f,Block); pointer(idtr,0xfff,Block+Size-0x1000);  /* the last byte of the block */
    CHECK(!ip_host_gate(Block,Size,gdtr,idtr,Block,Block+Size));
    CHECK(is(ip_host_gate(Block,Size,gdtr,idtr,Block+Size,Block+Size),"HOST CR3"));
    CHECK(is(ip_host_gate(Block,Size,gdtr,idtr,Block-0x1000,Block+Size),"HOST CR3"));
    CHECK(is(ip_host_gate(Block,Size,gdtr,idtr,Block,Block),"HOST STACK"));
    CHECK(is(ip_host_gate(Block,Size,gdtr,idtr,Block,Block+Size+16),"HOST STACK"));
    pointer(idtr,0x1000,Block+Size-0x1000);
    CHECK(is(ip_host_gate(Block,Size,gdtr,idtr,Block,Block+Size),"HOST IDT"));
    pointer(gdtr,0x2f,Block-1);
    CHECK(is(ip_host_gate(Block,Size,gdtr,idtr,Block,Block+Size),"HOST GDT"));
    pointer(gdtr,0x2f,Block+Size-0x2f);
    CHECK(is(ip_host_gate(Block,Size,gdtr,idtr,Block,Block+Size),"HOST GDT"));
    return 0;
}

enum { PoolPages=16 };
#define POOL_AT UINT64_C(0x00500000)
static __declspec(align(4096)) UINT64 pages[PoolPages][512];
static StockNptPool pool;

static void fresh(unsigned count)
{
    UINT64 root;
    memset(pages,0,sizeof pages);
    pool.virt=pages[0]; pool.phys=POOL_AT; pool.pages=count; pool.used=0;
    (void)stock_npt_pool_take(&pool,&root);
}

/* The leaf over `va`, or 0 when it is not mapped; ~0 for a table entry that is
 * wrong. The processor reads the root from CR3. */
static uint64_t leaf_of(uint64_t va)
{
    uint64_t table=POOL_AT;
    for (unsigned shift=39;;shift-=9) {
        if (table<POOL_AT || table>=POOL_AT+PoolPages*0x1000 || (table&0xfff)) return ~UINT64_C(0);
        const uint64_t e=pages[(table-POOL_AT)>>12][va>>shift&511];
        if (!(e&1)) return e ? ~UINT64_C(0) : 0;
        if (shift==12) return e;
        /* present, writable, accessed; not user, PWT, PCD, large or NX */
        if ((e&UINT64_C(0xfff0000000000fff))!=0x23) return ~UINT64_C(0);
        table=e&UINT64_C(0x000ffffffffff000);
    }
}

static const struct { uint64_t at, bytes; unsigned rights; } part[]={
    {0x003fe000,0x4000,IpMapExec},   /* over a 2 MiB boundary */
    {0x00402000,0x3000,IpMapWrite},
    {0x00405000,0x1000,IpMapRead},
    {0x40000000,0x1000,IpMapWrite},  /* another page directory */
    {0xfffff000,0x2000,IpMapRead},   /* over the 4 GiB boundary */
};
enum { Parts=sizeof part/sizeof part[0] };

static int check_map(void)
{
    fresh(PoolPages);
    for (unsigned i=0;i<Parts;++i) CHECK(!ip_host_map(&pool,POOL_AT,part[i].at,part[i].bytes,part[i].rights));
    for (uint64_t va=0;va<UINT64_C(0x100200000);va+=0x1000) {
        uint64_t want=0;
        for (unsigned i=0;i<Parts;++i) if (va>=part[i].at && va-part[i].at<part[i].bytes)
            want=va|(part[i].rights==IpMapExec ? UINT64_C(0x21) :
                     part[i].rights==IpMapWrite ? UINT64_C(0x8000000000000063) : UINT64_C(0x8000000000000021));
        CHECK(leaf_of(va)==want);
    }
    CHECK(leaf_of(UINT64_C(0x8000000000))==0);
    /* Taking a page out leaves its neighbours. */
    CHECK(ip_host_unmap(&pool,POOL_AT,0x00403000) && leaf_of(0x00403000)==0);
    CHECK(leaf_of(0x00402000)==UINT64_C(0x8000000000402063) && leaf_of(0x00404000)==UINT64_C(0x8000000000404063));
    CHECK(!ip_host_unmap(&pool,POOL_AT,0x00403000) && !ip_host_unmap(&pool,POOL_AT,UINT64_C(0x8000000000)));
    CHECK(!ip_host_unmap(&pool,POOL_AT,UINT64_C(0x1000000402000))); /* the walk reads bits 47:12 only */
    CHECK(leaf_of(0x00402000)!=0);
    /* The page that was taken out now shows another frame: read-only, no execution, WB. */
    CHECK(ip_host_leaf(&pool,POOL_AT,0x00403000)==&pages[(ip_host_leaf(&pool,POOL_AT,0x00402000)-&pages[0][0])>>9][3]);
    *ip_host_leaf(&pool,POOL_AT,0x00403000)=ip_host_peek(UINT64_C(0x123456789000));
    CHECK(leaf_of(0x00403000)==UINT64_C(0x8000123456789021));
    CHECK(leaf_of(0x00402000)==UINT64_C(0x8000000000402063) && leaf_of(0x00404000)==UINT64_C(0x8000000000404063));
    CHECK(ip_host_unmap(&pool,POOL_AT,0x00403000) && leaf_of(0x00403000)==0);
    CHECK(!ip_host_leaf(&pool,POOL_AT,UINT64_C(0x8000000000)) && !ip_host_leaf(&pool,POOL_AT,UINT64_C(0x1000000402000)));
    /* The registers of the APIC: writable, no execution, PWT (bit 3) and PCD (bit 4). The
     * entries above it keep both clear, which leaf_of() checks. */
    CHECK(!ip_host_map(&pool,POOL_AT,0xfee00000,0x1000,IpMapWrite|IpMapUncached));
    CHECK(leaf_of(0xfee00000)==UINT64_C(0x80000000fee0007b) && leaf_of(0xfee01000)==0);
    return 0;
}

static int check_map_refusals(void)
{
    fresh(PoolPages);
    CHECK(is(ip_host_map(&pool,POOL_AT,0x1000,0,IpMapRead),"HOST MAP RANGE"));
    CHECK(is(ip_host_map(&pool,POOL_AT,0x1800,0x1000,IpMapRead),"HOST MAP RANGE"));
    CHECK(is(ip_host_map(&pool,POOL_AT,0x1000,0x1800,IpMapRead),"HOST MAP RANGE"));
    CHECK(is(ip_host_map(&pool,POOL_AT,UINT64_C(0x800000000000),0x1000,IpMapRead),"HOST MAP RANGE"));
    CHECK(is(ip_host_map(&pool,POOL_AT,UINT64_C(0x7ffffffff000),0x2000,IpMapRead),"HOST MAP RANGE"));
    CHECK(is(ip_host_map(&pool,POOL_AT,0x1000,UINT64_C(0xfffffffffffff000),IpMapRead),"HOST MAP RANGE"));
    CHECK(is(ip_host_map(&pool,POOL_AT,0x1000,0x1000,IpMapWrite|IpMapExec),"HOST MAP RIGHTS"));
    CHECK(is(ip_host_map(&pool,POOL_AT,0x1000,0x1000,IpMapUncached),"HOST MAP RIGHTS"));
    CHECK(is(ip_host_map(&pool,POOL_AT,0x1000,0x1000,IpMapExec|IpMapUncached),"HOST MAP RIGHTS"));
    CHECK(pool.used==1); /* none of these took a page */
    CHECK(!ip_host_map(&pool,POOL_AT,0x1000,0x2000,IpMapWrite));
    CHECK(is(ip_host_map(&pool,POOL_AT,0x2000,0x1000,IpMapExec),"HOST MAP TWICE"));
    CHECK(leaf_of(0x2000)==UINT64_C(0x8000000000002063));
    fresh(3); /* the root and two of the three tables a page needs */
    CHECK(is(ip_host_map(&pool,POOL_AT,0x1000,0x1000,IpMapRead),"HOST MAP POOL"));
    fresh(4);
    CHECK(!ip_host_map(&pool,POOL_AT,0x1ff000,0x1000,IpMapRead));
    CHECK(is(ip_host_map(&pool,POOL_AT,0x200000,0x1000,IpMapRead),"HOST MAP POOL"));
    CHECK(is(ip_host_map(&pool,POOL_AT-0x1000,0x3000,0x1000,IpMapRead),"HOST MAP POOL"));
    return 0;
}

int main(void)
{
    if (check_gdt() || check_tss() || check_idt() || check_gate() || check_map() || check_map_refusals()) return 1;
    puts("ip_tables: GDT, TSS, IDT, host map and refusals passed");
    return 0;
}
