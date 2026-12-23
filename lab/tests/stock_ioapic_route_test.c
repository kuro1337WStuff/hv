/** @file Host control for I/O APIC routing by destination
 * (firmware/stock_ioapic_route.h).
 *
 *  1 Several vCPUs: physical and logical destinations, fixed and lowest
 *    priority, the refusals by name, level-triggered entries, the set of
 *    vCPUs to tell. The expected values are read from the Intel 82093AA
 *    datasheet (physical pp. 11-13) and APM vol. 2 (24593 Rev. 3.46) §16.6.
 *  2 One vCPU against the two paths the firmware has today, run themselves:
 *    stock_rtc_tick() (stock_uefi.h, entry 16) and the AHCI interrupt of
 *    stock_pei_mmio() (stock_pei_ports.h, entry 32). Both set an IRR bit from
 *    the low half alone. The router's result, after the merge of the inbox,
 *    has to be the same local APIC byte for byte, or the case has to fall
 *    under one entry of the list `differences`.
 *
 * MSVC only (#pragma include_alias stands in for the generated pin header).
 * From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_ioapic_route_test.c */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <intrin.h>

#define HV_STANDALONE_L2 1
#define HV_STOCK_UEFI 1
#define HV_STOCK_DRAM 1
#define HV_W01_FLASH_H /* staged flash loading: EFI protocols and build/w01_pin.h */
#define EFI_PAGE_SIZE 4096
#define FALSE 0
#define TRUE 1
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
typedef unsigned char BOOLEAN;
typedef int8_t INT8;
typedef int32_t INT32;
typedef int64_t INT64;
typedef struct EFI_BOOT_SERVICES EFI_BOOT_SERVICES;
typedef struct EFI_SYSTEM_TABLE EFI_SYSTEM_TABLE;

#include "../../firmware/hv_config.h"
#include "../../firmware/fixed_vmcb.h"
#include "../../firmware/q35_low_ram.h"
#include "../../firmware/hv_sha256.h"
static Q35LowRam stock_ram;
#include "../../firmware/w01_memory.h"
/* build.cmd generates stock_pei_pins.h from the pinned flash. No guest page is
 * admitted here: an empty stand-in table, and the include lands on a header
 * that is already in. */
#pragma include_alias("stock_pei_pins.h", "hv_config.h")
static const W01ExecPagePin stock_pei_exec_pins[1]={{0,{0}}};
#include "../../firmware/stock_image_pin.h"
static const StockImagePin stock_image_pins[1]={{0}};
static void stock_uart(const char *s) { (void)s; }
static void stock_uart_hex(UINT64 v) { (void)v; }
static void stock_observe(const char *label, UINT64 value) { (void)label; (void)value; }
static void pkg_observe(const char *label, UINT64 value) { (void)label; (void)value; }
#pragma warning(push)
#pragma warning(disable: 4505 4702)
#include "../../firmware/stock_uefi.h"
static void stock_ramfb_bind(StockPeiPorts *board) { (void)board; }
static void stock_scanout(uint64_t now_ns) { (void)now_ns; }
void StockSwitch(UINTN vmcb_pa, UINT64 frame[14], UINTN ext_host_pa, StockXstatePair *banks)
{ (void)vmcb_pa; (void)frame; (void)ext_host_pa; (void)banks; }
#pragma warning(pop)
#include "../../firmware/stock_ioapic_route.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
#define DEST(id) ((uint32_t)(id)<<24)
enum { Lowest=1<<8, Logical=1<<11, DeliveryStatus=1<<12, LowActive=1<<13, RemoteIrr=1<<14, Level=1<<15,
       Masked=1<<16 };

static const StockXapic cold=STOCK_XAPIC_COLD;

/* ---- A machine of n vCPUs: enabled local APICs, flat model, vCPU i < 8 with
 * logical id 1 << i. ---- */
typedef struct {
    StockXapic apic[STOCK_SMP_IPI_MAX_VCPUS];
    StockSmpIpiVcpu vcpu[STOCK_SMP_IPI_MAX_VCPUS];
    StockSmpIpi s;
} Machine;
static Machine m, before;
static uint32_t changed[STOCK_SMP_IPI_WORDS(STOCK_SMP_IPI_MAX_VCPUS)];
static int machine(unsigned n)
{
    StockXapic *list[STOCK_SMP_IPI_MAX_VCPUS];
    for (unsigned i=0;i<STOCK_SMP_IPI_MAX_VCPUS;++i) {
        m.apic[i]=cold; m.apic[i].svr=0x1ff; m.apic[i].ldr=i<8 ? DEST(1u<<i) : 0; list[i]=&m.apic[i];
    }
    return stock_smp_ipi_cold(&m.s,n,m.vcpu,list);
}
static StockIoapicVerdict route(uint32_t low, uint32_t high)
{
    memset(changed,0xa5,sizeof changed);
    before=m;
    return stock_ioapic_route(&m.s,low,high,changed);
}
static int asked(unsigned i, unsigned v) { return (m.vcpu[i].inbox[v>>5]>>(v&31))&1; }
static int told(unsigned i) { return (changed[i>>5]>>(i&31))&1; }
/* Exactly the vCPUs for which want() holds took vector v and are to be told;
 * no local APIC was written. */
static int reached(unsigned v, int (*want)(unsigned))
{
    for (unsigned i=0;i<m.s.count;++i)
        if (asked(i,v)!=want(i) || told(i)!=want(i)) return 0;
    return !memcmp(before.apic,m.apic,sizeof m.apic);
}
static unsigned only_one;
static int want_one(unsigned i) { return i==only_one; }
static int want_all(unsigned i) { (void)i; return 1; }
static int want_first_two(unsigned i) { return i<2; }
static int want_all_but_one(unsigned i) { return i!=only_one; }
/* Refused with verdict r: nothing written, nobody to tell. */
static int refused(uint32_t low, uint32_t high, StockIoapicVerdict r)
{
    if (route(low,high)!=r) return 0;
    for (unsigned w=0;w<STOCK_SMP_IPI_WORDS(m.s.count);++w) if (changed[w]) return 0;
    return !memcmp(before.apic,m.apic,sizeof m.apic) && !memcmp(before.vcpu,m.vcpu,sizeof m.vcpu);
}
static int only(uint32_t low, uint32_t high, unsigned v, unsigned vcpu)
{
    only_one=vcpu;
    return route(low,high)==StockIoapicRouted && reached(v,want_one);
}

static int destinations(void)
{
    /* Physical: the four bits 59:56 are the APIC ID; 0Fh is vCPU 15, not all. */
    for (unsigned id=0;id<16;++id) { CHECK(machine(40)); CHECK(only(0x31,DEST(id),0x31,id)); }
    CHECK(machine(40));
    CHECK(refused(0x31,DEST(0x10),StockIoapicPhysicalLimit) && refused(0x31,DEST(0x20),StockIoapicPhysicalLimit));
    CHECK(refused(0x31,DEST(0x23),StockIoapicPhysicalLimit) && refused(0x31,DEST(0xff),StockIoapicPhysicalLimit));
    CHECK(refused(0x31,DEST(0xf0),StockIoapicPhysicalLimit));
    /* The low 24 bits of the high half are reserved. */
    CHECK(only(0x31,DEST(2)|0xffffffu,0x31,2));
    CHECK(machine(4) && refused(0x31,DEST(4),StockIoapicNoTarget) && refused(0x31,DEST(15),StockIoapicNoTarget));
    /* Bits of the entry that the ICR uses for a shorthand, level or trigger
     * mode change nothing. */
    for (uint32_t bits=0x00020000u;bits;bits<<=1) { CHECK(machine(4)); CHECK(only(0x31|bits,DEST(2),0x31,2)); }

    /* Logical, flat model: a set of processors. */
    CHECK(machine(4) && route(0x32|Logical,DEST(3))==StockIoapicRouted && reached(0x32,want_first_two));
    CHECK(machine(4) && refused(0x32|Logical,DEST(0x10),StockIoapicNoTarget));
    CHECK(refused(0x32|Logical,DEST(0),StockIoapicNoTarget));
    /* FFh reaches every local APIC, more than one word of the set to tell. */
    CHECK(machine(255) && route(0x32|Logical,DEST(0xff))==StockIoapicRouted && reached(0x32,want_all));
    CHECK(changed[7]==0x7fffffffu);
    /* Logical destinations above 15 are eight bits, as written. */
    CHECK(machine(8) && only(0x33|Logical,DEST(0x80),0x33,7));
    /* Large boards: a logical destination names a vCPU at any index, under
     * fixed and under lowest priority, where the tie goes to the higher ID. */
    CHECK(machine(48)); m.apic[0].ldr=0; m.apic[40].ldr=DEST(1);
    CHECK(only(0x32|Logical,DEST(1),0x32,40));
    CHECK(machine(48)); m.apic[40].ldr=DEST(1);
    CHECK(only(0x40|Lowest|Logical,DEST(1),0x40,40));
    CHECK(machine(9) && route(0x32|Logical,DEST(3))==StockIoapicRouted && reached(0x32,want_first_two));
    CHECK(machine(254) && route(0x32|Logical,DEST(3))==StockIoapicRouted && reached(0x32,want_first_two));
    /* Cluster model. */
    CHECK(machine(3));
    for (unsigned i=0;i<3;++i) m.apic[i].dfr=0x0fffffffu;
    m.apic[0].ldr=DEST(0x11); m.apic[1].ldr=DEST(0x21); m.apic[2].ldr=DEST(0x22);
    CHECK(only(0x34|Logical,DEST(0x22),0x34,2));
    CHECK(refused(0x35|Logical,DEST(0x31),StockIoapicNoTarget));
    return 0;
}

static int lowest_priority(void)
{
    const uint32_t both=Lowest|Logical;
    /* A tie goes to the highest APIC ID; exactly one takes it. */
    CHECK(machine(3) && only(0x40|both,DEST(7),0x40,2));
    CHECK(machine(3) && only(0x40|both,DEST(3),0x40,1));
    CHECK(machine(3)); m.apic[0].tpr=0x30; m.apic[1].tpr=0x50; m.apic[2].tpr=0x80;
    CHECK(only(0x40|both,DEST(7),0x40,0));
    /* A request still in the inbox raises the arbitration priority, and makes
     * its vCPU the focus of the same vector. */
    CHECK(machine(2)); stock_smp_ipi_request(&m.vcpu[1],0x90);
    CHECK(only(0x40|both,DEST(3),0x40,0));
    CHECK(machine(2)); m.apic[0].tpr=0xf0; stock_smp_ipi_request(&m.vcpu[0],0x40);
    CHECK(route(0x40|both,DEST(3))==StockIoapicRouted && told(0) && !told(1) && !asked(1,0x40));
    /* Physical mode and the cluster model have no lowest priority. */
    CHECK(machine(3) && refused(0x40|Lowest,DEST(1),StockIoapicNoArbitration));
    CHECK(refused(0x40|Lowest,DEST(9),StockIoapicNoArbitration));
    for (unsigned i=0;i<3;++i) m.apic[i].dfr=0x0fffffffu;
    m.apic[0].ldr=DEST(0x11); m.apic[1].ldr=DEST(0x12);
    CHECK(refused(0x40|both,DEST(0x13),StockIoapicNoArbitration));
    CHECK(refused(0x40|both,DEST(0xff),StockIoapicNoArbitration));
    CHECK(refused(0x40|both,DEST(0x41),StockIoapicNoTarget));
    return 0;
}

static int refusals(void)
{
    CHECK(machine(3));
    /* Masked: ignored, whatever else the entry says. */
    CHECK(refused(0x31|Masked,DEST(1),StockIoapicMasked) && refused(0x0f|Masked|0x700,DEST(0xff),StockIoapicMasked));
    /* Delivery modes 010 to 111, each refused by name. */
    for (uint32_t mode=2;mode<8;++mode) {
        CHECK(refused(0x31|mode<<8,DEST(1),StockIoapicDeliveryMode));
        CHECK(refused(0x31|mode<<8|Logical,DEST(2),StockIoapicDeliveryMode));
    }
    /* The vector range is 10h to FEh. */
    CHECK(refused(0x00,DEST(1),StockIoapicVector) && refused(0x0f,DEST(1),StockIoapicVector));
    CHECK(refused(0xff,DEST(1),StockIoapicVector));
    CHECK(only(0x10,DEST(1),0x10,1));
    CHECK(only(0xfe,DEST(2),0xfe,2));
    /* A software-disabled local APIC does not accept; the others still do. */
    CHECK(machine(3)); m.apic[1].svr=0xff;
    CHECK(refused(0x31,DEST(1),StockIoapicNotAccepted));
    only_one=1;
    CHECK(route(0x31|Logical,DEST(0xff))==StockIoapicRouted && reached(0x31,want_all_but_one));
    CHECK(machine(3)); m.apic[0].svr=m.apic[1].svr=0xff;
    CHECK(refused(0x31|Lowest|Logical,DEST(3),StockIoapicNotAccepted));
    /* A target whose INIT is accepted and not applied: in the INIT state. */
    CHECK(machine(3) && stock_smp_ipi_send(&m.s,0,0x4500,DEST(1),0)==StockIpiDelivered);
    CHECK(refused(0x31,DEST(1),StockIoapicNotAccepted) && refused(0x31|Logical,DEST(2),StockIoapicNoTarget));
    only_one=1;
    CHECK(route(0x31|Logical,DEST(0xff))==StockIoapicRouted && reached(0x31,want_all_but_one));
    /* Without a set to tell, the delivery is the same. */
    CHECK(machine(3) && stock_ioapic_route(&m.s,0x31,DEST(2),0)==StockIoapicRouted && asked(2,0x31));
    static const char *const names[]={"ROUTED","MASKED","DELIVERY MODE","VECTOR","PHYSICAL ID ABOVE 15",
        "NO LOWEST PRIORITY","NO SUCH VCPU","APIC DISABLED"};
    for (unsigned v=0;v<StockIoapicVerdictCount;++v)
        CHECK(!strcmp(stock_ioapic_route_name((StockIoapicVerdict)v),names[v]));
    CHECK(!strcmp(stock_ioapic_route_name(StockIoapicVerdictCount),"UNKNOWN"));
    return 0;
}

/* A level-triggered, low-active entry is delivered like an edge, once per
 * call, and remote IRR neither blocks nor is produced. */
static int level_entries(void)
{
    const uint32_t entry=0x51|Level|LowActive|RemoteIrr|DeliveryStatus;
    CHECK(machine(2));
    CHECK(only(entry,DEST(1),0x51,1));
    CHECK(only(entry,DEST(1),0x51,1)); /* still pending: one request */
    stock_smp_ipi_merge(&m.vcpu[1]);
    CHECK((m.apic[1].irr[2]>>(0x51-64))&1);
    CHECK(only(entry,DEST(1),0x51,1)); /* asserted again after the merge */
    /* The trigger mode changes no rule: the targets and the refusals are those
     * of an edge entry. */
    const uint32_t level=Level|LowActive|RemoteIrr|DeliveryStatus;
    CHECK(machine(3) && only(0x40|Lowest|Logical|level,DEST(7),0x40,2));
    CHECK(machine(4) && route(0x32|Logical|level,DEST(3))==StockIoapicRouted && reached(0x32,want_first_two));
    CHECK(refused(0x0f|level,DEST(1),StockIoapicVector) && refused(0xff|level,DEST(1),StockIoapicVector));
    CHECK(refused(0x31|level,DEST(0x10),StockIoapicPhysicalLimit));
    CHECK(refused(0x40|Lowest|level,DEST(1),StockIoapicNoArbitration));
    return 0;
}

/* ====================== one vCPU against today ====================== */
static StockBoard board_today;

/* The RTC path: periodic interrupt on, the next edge due. */
static StockXapic today_rtc(const StockXapic *start, uint32_t low, uint32_t high)
{
    StockXapic a=*start;
    uint64_t next=1;
    board_today.ports.ioapic.redir[16]=low; board_today.ports.ioapic.redir[17]=high;
    stock_rtc_tick(&board_today.ports,&a,2,&next);
    return a;
}
/* The period of each rate, ns: MC146818A data sheet, table 5, 32.768 kHz. */
static const uint64_t rtc_period[16]={0,3906250,7812500,122070,244140,488281,976562,1953125,3906250,7812500,
    15625000,31250000,62500000,125000000,250000000,500000000};
/* Each rate from a cold beat: nothing one ns before its period, then the
 * interrupt and its flag, and the next edge one period on. */
static int rtc_rates(void)
{
    board_today.ports.ioapic.redir[16]=0x31;
    stock_ram.cmos_written[0x0a]=1;
    for (unsigned rate=0;rate<16;++rate) {
        const uint64_t start=UINT64_C(5000000000), edge=start+rtc_period[rate];
        StockXapic a=cold;
        uint64_t next=0;
        stock_ram.cmos[0x0a]=(uint8_t)(0x20|rate); stock_ram.cmos[0x0c]=0;
        stock_rtc_tick(&board_today.ports,&a,start,&next);
        if (!rate) {
            stock_rtc_tick(&board_today.ports,&a,2*start,&next);
            CHECK(!next && !a.irr[1] && !stock_ram.cmos[0x0c]);
            continue;
        }
        stock_rtc_tick(&board_today.ports,&a,edge-1,&next);
        CHECK(next==edge && !a.irr[1] && !stock_ram.cmos[0x0c]);
        stock_rtc_tick(&board_today.ports,&a,edge,&next);
        CHECK(next==edge+rtc_period[rate] && a.irr[1]==1u<<(0x31-32) && stock_ram.cmos[0x0c]==0x40);
    }
    stock_ram.cmos_written[0x0a]=0; stock_ram.cmos[0x0a]=0; stock_ram.cmos[0x0c]=0;
    return 0;
}
/* PIE = 0: a guest that polls register C sees PF once per period and gets no
 * interrupt. PIE set in the middle of a period: the interrupt at its end. */
static int rtc_flag_alone(void)
{
    const uint64_t start=UINT64_C(5000000000), period=976562;
    uint64_t *const second=&board_today.ports.rtc_edge_ns, next=0, now=start;
    StockXapic a=cold;
    board_today.ports.ioapic.redir[16]=0x31;
    stock_ram.cmos[0x0b]=0x02; stock_ram.cmos[0x0c]=0;
    *second=UINT64_C(1)<<62; /* no update flag in between */
    stock_rtc_tick(&board_today.ports,&a,now,&next);
    for (unsigned n=0;n<3;++n) {
        now+=period-1; stock_rtc_tick(&board_today.ports,&a,now,&next);
        CHECK(q35_rtc_read(&stock_ram,second,0x0c,now)==0);
        now+=1; stock_rtc_tick(&board_today.ports,&a,now,&next);
        CHECK(q35_rtc_read(&stock_ram,second,0x0c,now)==0x40 && q35_rtc_read(&stock_ram,second,0x0c,now)==0);
        CHECK(!a.irr[1]);
    }
    q35_rtc_write(&stock_ram,second,0x0b,0x42,now+period/2);
    stock_rtc_tick(&board_today.ports,&a,now+period-1,&next); CHECK(!a.irr[1]);
    stock_rtc_tick(&board_today.ports,&a,now+period,&next); CHECK(a.irr[1]==1u<<(0x31-32));
    CHECK(q35_rtc_read(&stock_ram,second,0x0c,now+period)==0xc0);
    /* From 2 Hz to 8192 Hz: the first edge is one new period away at most. */
    now+=period; next=0; a=cold;
    q35_rtc_write(&stock_ram,second,0x0a,0x2f,now); stock_rtc_tick(&board_today.ports,&a,now,&next);
    CHECK(next==now+500000000);
    q35_rtc_write(&stock_ram,second,0x0a,0x23,now); stock_rtc_tick(&board_today.ports,&a,now,&next);
    CHECK(next==now+122070 && !a.irr[1]);
    stock_ram.cmos_written[0x0a]=0; stock_ram.cmos[0x0a]=0; stock_ram.cmos[0x0c]=0;
    *second=Q35_RTC_FIRST_EDGE_NS;
    return 0;
}
/* The AHCI path: a read of GHC while the port interrupt is pending and enabled. */
static int ahci_served;
static StockXapic today_ahci(const StockXapic *start, uint32_t low, uint32_t high)
{
    StockXapic a=*start;
    uint32_t value=0;
    board_today.ports.ioapic.redir[32]=low; board_today.ports.ioapic.redir[33]=high;
    ahci_served=stock_pei_mmio(&board_today.ports,&a,UINT64_C(0xc0000004),4,1,&value);
    return a;
}

typedef struct {
    const char *name, *source;
    StockIoapicVerdict verdict;
    int (*applies)(const StockXapic *start, uint32_t low, uint32_t high);
    unsigned long seen;
} Difference;
static int not_addressed(const StockXapic *a, uint32_t low, uint32_t high)
{
    const unsigned dest=high>>24, id=a->ldr>>24, model=a->dfr>>28;
    if (dest==0xffu) return 0;
    if (!(low&Logical)) return dest!=0;
    return !(model==0xfu ? (id&dest)!=0 : model==0u && (id>>4)==(dest>>4) && (id&dest&0xfu)!=0);
}
static int other_mode(const StockXapic *a, uint32_t low, uint32_t high)
{ (void)a; (void)high; return ((low>>8)&7u)>1u; }
static int vector_ff(const StockXapic *a, uint32_t low, uint32_t high)
{ (void)a; (void)high; return (low&0xffu)==0xffu; }
static int physical_high(const StockXapic *a, uint32_t low, uint32_t high)
{ (void)a; return !(low&Logical) && (high>>28)!=0; }
static int no_arbitration(const StockXapic *a, uint32_t low, uint32_t high)
{ (void)high; return ((low>>8)&7u)==1u && (!(low&Logical) || (a->dfr>>28)!=0xfu); }
static int software_disabled(const StockXapic *a, uint32_t low, uint32_t high)
{ (void)low; (void)high; return !(a->svr&StockApicEnable); }

/* Every accepted difference: today the IRR bit is set from vector and mask
 * alone; here it is not. An entry that no case produces fails the test. */
static Difference differences[]={
    { "the destination does not name the vCPU",
      "82093AA p. 11: the destination field names the APIC ID (physical) or a set of processors (logical)",
      StockIoapicNoTarget, not_addressed, 0 },
    { "SMI, NMI, INIT, ExtINT or a reserved delivery mode",
      "82093AA p. 13: none of these delivers the vector as a fixed interrupt",
      StockIoapicDeliveryMode, other_mode, 0 },
    { "vector FFh", "82093AA p. 13: \"Vector values range from 10h to FEh.\"", StockIoapicVector, vector_ff, 0 },
    { "physical destination with bits 63:60 set",
      "82093AA pp. 11-12: the physical APIC ID is bits 59:56; the board does not guess another rule",
      StockIoapicPhysicalLimit, physical_high, 0 },
    { "lowest priority in physical or cluster mode",
      "APM vol. 2 pp. 1139-1140: the lowest priority message type is not supported there",
      StockIoapicNoArbitration, no_arbitration, 0 },
    { "software-disabled local APIC",
      "APM vol. 2 p. 1123: with APIC_SW_EN clear, fixed and lowest-priority interrupts are not accepted",
      StockIoapicNotAccepted, software_disabled, 0 },
};
enum { Differences=sizeof differences/sizeof differences[0] };

static unsigned long cases, delivered, same_without;
/* One case: both present paths and the router from the same local APIC. */
static int one_case(const StockXapic *start, uint32_t low, uint32_t high)
{
    const StockXapic old=today_rtc(start,low,high), disk=today_ahci(start,low,high);
    CHECK(ahci_served && !memcmp(&old,&disk,sizeof old)); /* the two paths do the same */
    StockXapic a=*start;
    StockSmpIpi s; StockSmpIpiVcpu one; StockXapic *list[1]={&a}; uint32_t set=0xa5a5a5a5u;
    CHECK(stock_smp_ipi_cold(&s,1,&one,list));
    const StockIoapicVerdict verdict=stock_ioapic_route(&s,low,high,&set);
    CHECK(!memcmp(&a,start,sizeof a)); /* only the owner writes IRR */
    CHECK(set==(uint32_t)(verdict==StockIoapicRouted));
    stock_smp_ipi_merge(&one);
    ++cases;
    const unsigned v=low&0xffu;
    if (verdict==StockIoapicRouted) { ++delivered; CHECK((a.irr[v>>5]>>(v&31))&1); }
    else CHECK(!memcmp(&a,start,sizeof a));
    if (!memcmp(&a,&old,sizeof a)) { same_without+=verdict!=StockIoapicRouted; return 0; }
    for (unsigned d=0;d<Differences;++d) {
        if (differences[d].verdict!=verdict || !differences[d].applies(start,low,high)) continue;
        StockXapic expect=old;
        expect.irr[v>>5]=(expect.irr[v>>5]&~(1u<<(v&31))) | (start->irr[v>>5]&(1u<<(v&31)));
        if (!memcmp(&expect,&a,sizeof a)) { ++differences[d].seen; return 0; }
    }
    fprintf(stderr,"unlisted difference: svr=%x ldr=%x dfr=%x entry=%08x:%08x verdict=%s\n",
            start->svr,start->ldr,start->dfr,high,low,stock_ioapic_route_name(verdict));
    return 1;
}

static uint64_t seed=UINT64_C(0x9e3779b97f4a7c15);
static uint32_t random32(void) { seed^=seed<<13; seed^=seed>>7; seed^=seed<<17; return (uint32_t)(seed>>16); }

static int differential(void)
{
    static const uint32_t svrs[]={0xff,0x1ff}, dfrs[]={0xffffffffu,0x0fffffffu,0x5fffffffu};
    static const uint32_t ldrs[]={0,0x01,0x11,0x80,0xff};
    static const uint32_t dests[]={0,1,2,0x0f,0x10,0x11,0x21,0x80,0xf0,0xfe,0xff};
    static const uint32_t vectors[]={0,0x0f,0x10,0x31,0xfe,0xff};
    static const uint32_t extra[]={0,LowActive|Level,RemoteIrr,DeliveryStatus,0xfffe0000u};

    stock_ram.backing_pa=0x1000;
    stock_ram.cmos_written[0x0b]=1; stock_ram.cmos[0x0b]=0x42;
    board_today.ports.ram=&stock_ram; board_today.ports.rtc_edge_ns=Q35_RTC_FIRST_EDGE_NS;
    board_today.ports.pci.ahci_bar=0xc0000000u; board_today.ports.pci.ahci_cmd=2;
    board_today.ports.ahci.ghc=2; board_today.ports.ahci.is=1;
    board_today.ports.ahci.pxis=1; board_today.ports.ahci.pxie=1;

    /* Both paths do set a bit for a plain entry, or nothing below means
     * anything. */
    { StockXapic a=cold, r=today_rtc(&a,0x31,0), d=today_ahci(&a,0x41,0);
      CHECK(r.irr[1]==1u<<(0x31-32) && d.irr[2]==1u<<(0x41-64) && ahci_served);
      /* The flag of that edge stands in register C, with IRQF, until it is read. */
      CHECK(q35_rtc_read(&stock_ram,&board_today.ports.rtc_edge_ns,0x0c,0)==0xc0 &&
            q35_rtc_read(&stock_ram,&board_today.ports.rtc_edge_ns,0x0c,0)==0); }

    CHECK(!rtc_rates());
    CHECK(!rtc_flag_alone());

    /* Every field against a set of local APIC states. */
    for (unsigned sv=0;sv<2;++sv) for (unsigned df=0;df<3;++df) for (unsigned ld=0;ld<5;++ld) {
        StockXapic start=cold;
        start.svr=svrs[sv]; start.dfr=dfrs[df]; start.ldr=DEST(ldrs[ld]);
        for (uint32_t mode=0;mode<8;++mode) for (unsigned dm=0;dm<2;++dm) for (unsigned mask=0;mask<2;++mask)
        for (unsigned x=0;x<5;++x) for (unsigned de=0;de<11;++de) for (unsigned ve=0;ve<6;++ve) {
            const uint32_t low=vectors[ve]|mode<<8|(dm?Logical:0)|(mask?Masked:0)|extra[x];
            if (one_case(&start,low,DEST(dests[de]))) return 1;
        }
    }
    /* Every vector with every destination, fixed and lowest priority. */
    for (unsigned sv=0;sv<2;++sv) {
        StockXapic start=cold;
        start.svr=svrs[sv]; start.ldr=DEST(0x04);
        for (unsigned ve=0;ve<256;++ve) for (unsigned de=0;de<256;++de)
        for (uint32_t mode=0;mode<2;++mode) for (unsigned dm=0;dm<2;++dm)
            if (one_case(&start,ve|mode<<8|(dm?Logical:0),DEST(de))) return 1;
    }
    /* Any two words the guest may write, any local APIC state. */
    for (unsigned n=0;n<500000;++n) {
        StockXapic start=cold;
        start.svr=random32()&0x3ffu; start.tpr=random32()&0xffu;
        start.ldr=random32()&0xff000000u;
        start.dfr=(random32()&1u ? 0xf0000000u : random32()&0xf0000000u)|0x0fffffffu;
        for (unsigned w=0;w<8;++w) { start.irr[w]=random32()&random32(); start.isr[w]=random32()&random32()&random32(); }
        const uint32_t low=random32() & (random32()&1u ? 0xffffffffu : ~(uint32_t)(Masked|0x600));
        const uint32_t high=random32() & (random32()&1u ? 0xffffffffu : 0x0fffffffu);
        if (one_case(&start,low,high)) return 1;
    }
    for (unsigned d=0;d<Differences;++d) CHECK(differences[d].seen);
    CHECK(delivered>10000 && same_without>10000);
    return 0;
}

int main(void)
{
    if (destinations() || lowest_priority() || refusals() || level_entries() || differential()) return 1;
    printf("stock I/O APIC routing: physical (IDs 0 to 15) and logical destinations, fixed and lowest priority, "
           "refusals by name, level entries; %lu one-vCPU cases against the RTC and AHCI paths with %u listed "
           "differences: PASS\n",cases,(unsigned)Differences);
    return 0;
}
