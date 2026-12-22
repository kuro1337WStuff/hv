/** @file Host control for guest IPI routing and the INIT/SIPI start state
 * machine of a multi-vCPU guest. No VMCB is executed and no physical APIC
 * is touched; the VMCB here is a plain 4 KiB buffer.
 *
 * The last part is a differential test: for one vCPU the router is compared
 * with the ICR code of stock_apic_mmio() (stock_xapic.h) over every message
 * type, shorthand, destination mode, level, trigger mode and a set of
 * destinations, vectors and local APIC states. Every difference has to be on
 * the list `differences`. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_smp_ipi.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

enum { Fixed=0, Lowest=1<<8, Smi=2<<8, RemoteRead=3<<8, Nmi=4<<8, Init=5<<8, Sipi=6<<8, ExtInt=7<<8,
       Logical=1<<11, Assert=1<<14, Level=1<<15, Self=1<<18, AllIncl=2<<18, AllExcl=3<<18 };
#define DEST(id) ((uint32_t)(id)<<24)
static const StockXapic cold=STOCK_XAPIC_COLD;
static int irr(const StockXapic *a, unsigned v) { return (a->irr[v>>5]>>(v&31))&1; }

/* One machine: `n` vCPUs, every local APIC software-enabled, flat model,
 * vCPU i with logical id 1 << i while i < 8. */
typedef struct {
    StockXapic apic[STOCK_SMP_IPI_MAX_VCPUS];
    StockSmpIpiVcpu vcpu[STOCK_SMP_IPI_MAX_VCPUS];
    StockSmpIpi s;
    uint32_t changed[STOCK_SMP_IPI_WORDS(STOCK_SMP_IPI_MAX_VCPUS)];
} Machine;
static Machine m;
static int machine(unsigned n)
{
    StockXapic *list[STOCK_SMP_IPI_MAX_VCPUS];
    for (unsigned i=0;i<STOCK_SMP_IPI_MAX_VCPUS;++i) {
        m.apic[i]=cold; m.apic[i].svr=0x1ff; m.apic[i].ldr=i<8 ? DEST(1u<<i) : 0; list[i]=&m.apic[i];
    }
    return stock_smp_ipi_cold(&m.s,n,m.vcpu,list);
}
static StockIpiVerdict send(unsigned from, uint32_t low, uint32_t high)
{ return stock_smp_ipi_send(&m.s,from,low,high,m.changed); }
/* No target model and no request field differs from the snapshot. */
static Machine before;
static void snapshot(void) { before=m; }
static int untouched(void)
{
    return !memcmp(before.apic,m.apic,sizeof m.apic) && !memcmp(before.vcpu,m.vcpu,sizeof m.vcpu);
}
static int changed_is(uint32_t word0)
{
    if (m.changed[0]!=word0) return 0;
    for (unsigned w=1;w<STOCK_SMP_IPI_WORDS(m.s.count);++w) if (m.changed[w]) return 0;
    return 1;
}

static int start_and_fixed(void)
{
    StockXapic *list[4]={&m.apic[0],&m.apic[1],&m.apic[2],0};
    CHECK(machine(2));
    before=m;
    CHECK(!stock_smp_ipi_cold(&m.s,0,m.vcpu,list) && !stock_smp_ipi_cold(&m.s,4,m.vcpu,list));
    CHECK(!stock_smp_ipi_cold(&m.s,2,0,list) && !stock_smp_ipi_cold(&m.s,STOCK_SMP_IPI_MAX_VCPUS+1,m.vcpu,list));
    CHECK(!memcmp(&m,&before,sizeof m));
    CHECK(m.s.count==2 && m.vcpu[0].life==StockVcpuStarted && m.vcpu[1].life==StockVcpuWaitSipi);

    /* An IPI to a vCPU that does not exist is dropped by name, nothing changes. */
    snapshot();
    CHECK(send(0,Fixed|0x40,DEST(2))==StockIpiNoTarget && changed_is(0));
    CHECK(send(0,Sipi|0x10,DEST(5))==StockIpiNoTarget && send(0,Init|Assert,DEST(7))==StockIpiNoTarget);
    CHECK(send(0,Nmi,DEST(2))==StockIpiNoTarget);
    CHECK(m.s.dropped==4 && m.s.sent==4 && untouched());
    CHECK(!strcmp(stock_smp_ipi_name(StockIpiNoTarget),"NO SUCH VCPU"));

    /* OVMF/Windows sequence: INIT (all excluding self), SIPI, SIPI. The
     * INIT is only requested: the model is the owner's to reset. */
    m.apic[1].irr[2]=0x10; m.apic[1].tpr=0x20; m.apic[1].nmi=1; snapshot();
    CHECK(send(0,Init|Assert|AllExcl,0)==StockIpiDelivered && changed_is(2));
    CHECK(m.vcpu[1].init_req==1 && !m.vcpu[1].startup_req && m.vcpu[1].life==StockVcpuWaitSipi && m.s.init_accepted==1);
    CHECK(!memcmp(before.apic,m.apic,sizeof m.apic)); /* accepted INIT: no model is touched */
    snapshot();
    CHECK(send(0,Init|Level|AllExcl,0)==StockIpiDeassert && m.s.init_accepted==1 && untouched() && changed_is(0));
    CHECK(send(0,Sipi|AllExcl|0x9f,0)==StockIpiDelivered && changed_is(2));
    CHECK(m.vcpu[1].life==StockVcpuStarted && m.vcpu[1].startup_vector==0x9f && m.vcpu[1].startup_req==1 &&
          m.vcpu[1].init_req==1 && m.s.sipi_accepted==1);
    /* Second SIPI (different vector on purpose): ignored, first vector kept. */
    snapshot();
    CHECK(send(0,Sipi|AllExcl|0x77,0)==StockIpiSipiIgnored && untouched() && changed_is(0));
    CHECK(m.s.sipi_ignored==1 && m.s.sipi_accepted==1);
    /* SIPI to a running vCPU, by id and from the AP toward the BSP: ignored. */
    CHECK(send(0,Sipi|0x12,DEST(1))==StockIpiSipiIgnored);
    CHECK(send(1,Sipi|0x12,DEST(0))==StockIpiSipiIgnored && m.vcpu[0].life==StockVcpuStarted);
    CHECK(send(1,Sipi|0x12,DEST(1))==StockIpiSipiIgnored && untouched() && m.s.sipi_ignored==3);
    /* A later INIT drops a start request that was not applied. */
    CHECK(send(0,Init|Assert,DEST(1))==StockIpiDelivered && m.vcpu[1].init_req && !m.vcpu[1].startup_req &&
          m.vcpu[1].life==StockVcpuWaitSipi);

    /* Fixed IPIs between vCPUs: refused while the target LAPIC is disabled. */
    CHECK(machine(3));
    m.apic[1].svr=0xff; snapshot();
    CHECK(send(0,Fixed|0xe1,DEST(1))==StockIpiNotAccepted && untouched() && changed_is(0));
    m.apic[1].svr=0x1ff;
    CHECK(send(0,Fixed|0xe1,DEST(1))==StockIpiDelivered && changed_is(2) && irr(&m.apic[1],0xe1) && !irr(&m.apic[0],0xe1));
    CHECK(send(1,Fixed|0x2f,DEST(0))==StockIpiDelivered && irr(&m.apic[0],0x2f) && changed_is(1));
    CHECK(send(1,Fixed|Self|0x30,DEST(0))==StockIpiDelivered && changed_is(2) && irr(&m.apic[1],0x30) && !irr(&m.apic[0],0x30));
    CHECK(send(1,Fixed|AllIncl|0x31,0)==StockIpiDelivered && changed_is(7) && irr(&m.apic[0],0x31) && irr(&m.apic[1],0x31));
    CHECK(send(0,Fixed|0x32,DEST(0xff))==StockIpiDelivered && changed_is(7) && irr(&m.apic[2],0x32));
    CHECK(send(2,Fixed|AllExcl|0x33,0)==StockIpiDelivered && changed_is(3) && !irr(&m.apic[2],0x33));
    /* One of several targets disabled: the others take it, it is left out. */
    m.apic[1].svr=0xff;
    CHECK(send(0,Fixed|AllIncl|0x34,0)==StockIpiDelivered && changed_is(5) && !irr(&m.apic[1],0x34));
    /* Illegal vector: sender latches a send error, nothing is delivered. */
    CHECK(machine(2));
    CHECK(send(1,Fixed|0x0f,DEST(0))==StockIpiBadVector && (m.apic[1].errors&0x20) && !m.apic[0].errors &&
          !irr(&m.apic[0],0x0f) && changed_is(0));
    /* NMI IPI: the target's latch. Also to a software-disabled target
     * (APM vol. 2 §16.3.1: NMI may be accepted). */
    m.apic[1].svr=0xff;
    CHECK(send(0,Nmi,DEST(1))==StockIpiDelivered && m.apic[1].nmi==1 && !m.apic[0].nmi && changed_is(2));
    CHECK(send(1,Nmi|AllExcl,0)==StockIpiDelivered && m.apic[0].nmi==1 && changed_is(1));

    /* Logical destinations: flat and cluster models, per-target DFR. */
    CHECK(machine(2));
    CHECK(send(0,Fixed|Logical|0x50,DEST(2))==StockIpiDelivered && changed_is(2));
    CHECK(send(0,Fixed|Logical|0x50,DEST(3))==StockIpiDelivered && changed_is(3));
    CHECK(send(0,Fixed|Logical|0x50,DEST(4))==StockIpiNoTarget && changed_is(0));
    CHECK(send(0,Fixed|Logical|0x50,DEST(0xff))==StockIpiDelivered && changed_is(3));
    m.apic[0].dfr=m.apic[1].dfr=0x0fffffffu; m.apic[0].ldr=DEST(0x11); m.apic[1].ldr=DEST(0x22);
    CHECK(send(0,Fixed|Logical|0x50,DEST(0x21))==StockIpiNoTarget);
    CHECK(send(0,Fixed|Logical|0x50,DEST(0x22))==StockIpiDelivered && changed_is(2));
    CHECK(send(0,Fixed|Logical|0x50,DEST(0x13))==StockIpiDelivered && changed_is(1));
    CHECK(send(0,Fixed|Logical|0x50,DEST(0xff))==StockIpiDelivered && changed_is(3));

    /* Message types that are not modelled are named, never absorbed. */
    snapshot();
    { const uint64_t dropped=m.s.dropped;
      CHECK(send(0,Smi,DEST(1))==StockIpiBadType && send(0,ExtInt|0x20,DEST(1))==StockIpiBadType &&
            send(0,RemoteRead|0x20,DEST(1))==StockIpiBadType);
      CHECK(m.s.dropped==dropped+3 && untouched() && changed_is(0)); }
    return 0;
}

/* §5.6 item 1: arbitration by APR, highest-ID tie, focus processor. */
static int lowest_priority_arbitration(void)
{
    const uint32_t both=Lowest|Logical;
    CHECK(machine(3));
    /* A tie goes to the highest APIC ID. */
    CHECK(send(0,both|0x40,DEST(3))==StockIpiDelivered && changed_is(2) && !irr(&m.apic[0],0x40));
    /* The lower task priority wins. */
    CHECK(machine(3)); m.apic[0].tpr=0x80; m.apic[1].tpr=0x20;
    CHECK(send(0,both|0x60,DEST(3))==StockIpiDelivered && changed_is(2));
    CHECK(machine(3)); m.apic[0].tpr=0x20; m.apic[1].tpr=0x90;
    CHECK(send(1,both|0x61,DEST(3))==StockIpiDelivered && changed_is(1));
    /* A requested vector raises the arbitration priority; the processor
     * priority would not see it. */
    CHECK(machine(3)); m.apic[1].irr[0x90>>5]|=1u<<(0x90&31); m.apic[0].tpr=0x50;
    CHECK(send(2,both|0x40,DEST(3))==StockIpiDelivered && changed_is(1));
    /* So does an interrupt in service. */
    CHECK(machine(3)); m.apic[1].isr[0x90>>5]|=1u<<(0x90&31); m.apic[0].tpr=0x50;
    CHECK(send(2,both|0x40,DEST(3))==StockIpiDelivered && changed_is(1));
    /* Only the Arbitration Priority field is compared: the sub-class does
     * not break a tie. */
    CHECK(machine(3)); m.apic[0].tpr=0x20; m.apic[1].tpr=0x25;
    CHECK(send(2,both|0x40,DEST(3))==StockIpiDelivered && changed_is(2));
    CHECK(machine(3)); m.apic[0].tpr=0x25; m.apic[1].tpr=0x20;
    CHECK(send(2,both|0x40,DEST(3))==StockIpiDelivered && changed_is(2));
    /* Focus processor: the vector is already requested (or in service)
     * there, so it takes it in spite of its higher priority. */
    CHECK(machine(3)); m.apic[0].tpr=0xf0; m.apic[0].irr[0x40>>5]|=1u<<(0x40&31);
    CHECK(send(2,both|0x40,DEST(3))==StockIpiDelivered && changed_is(1) && !irr(&m.apic[1],0x40));
    CHECK(machine(3)); m.apic[0].tpr=0xf0; m.apic[0].isr[0x40>>5]|=1u<<(0x40&31);
    CHECK(send(2,both|0x40,DEST(3))==StockIpiDelivered && changed_is(1));
    /* Focus checking disabled by spurious-vector bit 9: arbitration. */
    CHECK(machine(3)); m.apic[0].tpr=0xf0; m.apic[0].irr[0x40>>5]|=1u<<(0x40&31); m.apic[0].svr=0x3ff;
    CHECK(send(2,both|0x40,DEST(3))==StockIpiDelivered && changed_is(2));
    /* A disabled local APIC is no candidate, focus or not; none at all is
     * APIC DISABLED. */
    CHECK(machine(3)); m.apic[1].svr=0xff; m.apic[1].irr[0x40>>5]|=1u<<(0x40&31); m.apic[0].tpr=0xf0;
    CHECK(send(2,both|0x40,DEST(3))==StockIpiDelivered && changed_is(1));
    m.apic[0].svr=0xff;
    CHECK(send(2,both|0x41,DEST(3))==StockIpiNotAccepted && changed_is(0));
    /* Outside the destination a lower priority does not count. */
    CHECK(machine(3)); m.apic[0].tpr=0x80; m.apic[1].tpr=0x90;
    CHECK(send(2,both|0x40,DEST(3))==StockIpiDelivered && changed_is(1) && !irr(&m.apic[2],0x40));
    /* FFh reaches all three; the lowest one takes it. */
    CHECK(machine(3)); m.apic[0].tpr=0x80; m.apic[2].tpr=0x90;
    CHECK(send(2,both|0x40,DEST(0xff))==StockIpiDelivered && changed_is(2));
    return 0;
}

/* §5.6 item 2: lowest priority exists for flat logical destinations only. */
static int lowest_priority_modes(void)
{
    CHECK(machine(3)); snapshot();
    CHECK(send(0,Lowest|0x40,DEST(1))==StockIpiBadType && untouched() && changed_is(0));
    CHECK(send(0,Lowest|0x40,DEST(0xff))==StockIpiBadType && untouched());
    m.apic[0].dfr=m.apic[1].dfr=m.apic[2].dfr=0x0fffffffu; m.apic[0].ldr=DEST(0x11); m.apic[1].ldr=DEST(0x12);
    snapshot();
    CHECK(send(0,Lowest|Logical|0x40,DEST(0x13))==StockIpiBadType && untouched() && changed_is(0));
    CHECK(send(0,Lowest|Logical|0x40,DEST(0xff))==StockIpiBadType && untouched());
    return 0;
}

/* §5.6 item 3: Table 16-4 gives lowest priority, NMI, INIT and STARTUP an
 * explicit destination or "all excluding self" only. */
static int shorthands(void)
{
    static const uint32_t types[]={Lowest|Logical,Nmi,Init|Assert,Sipi};
    CHECK(machine(3)); snapshot();
    for (unsigned t=0;t<4;++t)
        for (uint32_t sh=Self;sh<=AllIncl;sh+=Self) {
            CHECK(send(1,types[t]|sh|0x40,DEST(1))==StockIpiBadType);
            CHECK(untouched() && changed_is(0));
        }
    CHECK(send(1,Lowest|Logical|AllExcl|0x40,0)==StockIpiBadType && untouched());
    /* Fixed messages keep both shorthands. */
    CHECK(send(1,Fixed|Self|0x40,0)==StockIpiDelivered && send(1,Fixed|AllIncl|0x40,0)==StockIpiDelivered);
    return 0;
}

/* §5.6 item 4: an INIT that addressed vCPU 0 says so. */
static int init_to_bsp(void)
{
    CHECK(machine(3));
    CHECK(send(1,Init|Assert|AllExcl,0)==StockIpiInitBsp && changed_is(4));
    CHECK(!m.vcpu[0].init_req && m.vcpu[0].life==StockVcpuStarted && m.vcpu[2].init_req && !m.vcpu[1].init_req);
    CHECK(m.s.init_accepted==1 && m.s.dropped==1 && !strcmp(stock_smp_ipi_name(StockIpiInitBsp),"INIT TO BSP"));
    CHECK(machine(3)); snapshot();
    CHECK(send(1,Init|Assert,DEST(0))==StockIpiInitBsp && untouched());
    CHECK(send(1,Init|Assert,DEST(1))==StockIpiInitSelf && untouched());
    CHECK(send(0,Init|Assert,DEST(0))==StockIpiInitBsp && untouched());
    CHECK(send(1,Init|Assert,DEST(2))==StockIpiDelivered && changed_is(4));
    return 0;
}

/* §5.6 item 5: no 32-bit mask and no array of eight. */
static int many_vcpus(void)
{
    CHECK(STOCK_SMP_IPI_WORDS(32)==1 && STOCK_SMP_IPI_WORDS(33)==2 && STOCK_SMP_IPI_WORDS(255)==8);
    CHECK(machine(255) && m.vcpu[254].life==StockVcpuWaitSipi);
    CHECK(send(0,Fixed|0x40,DEST(40))==StockIpiDelivered && irr(&m.apic[40],0x40) && !irr(&m.apic[8],0x40) &&
          m.changed[0]==0 && m.changed[1]==1u<<8);
    CHECK(send(0,Fixed|0x41,DEST(254))==StockIpiDelivered && irr(&m.apic[254],0x41) && m.changed[7]==1u<<30);
    CHECK(send(0,Nmi,DEST(33))==StockIpiDelivered && m.apic[33].nmi==1 && !m.apic[1].nmi);
    CHECK(send(33,Init|Assert|AllExcl,0)==StockIpiInitBsp && m.s.init_accepted==253);
    for (unsigned i=1;i<255;++i) {
        const unsigned want=i!=33;
        CHECK(m.vcpu[i].init_req==want && ((m.changed[i>>5]>>(i&31))&1u)==want);
    }
    CHECK(!m.vcpu[0].init_req && !(m.changed[0]&1u) && !(m.changed[7]>>31));
    /* The sender of that INIT kept its wait for STARTUP from the cold state,
     * so all 254 others take this one. */
    CHECK(send(0,Sipi|AllExcl|0x08,0)==StockIpiDelivered && m.s.sipi_accepted==254 && m.vcpu[254].startup_req &&
          m.vcpu[254].startup_vector==0x08 && m.vcpu[33].life==StockVcpuStarted && m.vcpu[0].startup_req==0);
    /* Without a changed set the message is applied the same way. */
    CHECK(machine(40) && stock_smp_ipi_send(&m.s,0,Fixed|0x42,DEST(39),0)==StockIpiDelivered && irr(&m.apic[39],0x42));
    return 0;
}

/* §5.6 item 6: the software enable bit decides for fixed and lowest
 * priority, also for a message to the sender itself. */
static int disabled_target(void)
{
    CHECK(machine(1)); m.apic[0].svr=0xff; snapshot();
    CHECK(send(0,Fixed|Self|0x40,0)==StockIpiNotAccepted && untouched() && changed_is(0));
    CHECK(send(0,Lowest|Logical|0x40,DEST(1))==StockIpiNotAccepted && untouched());
    CHECK(!strcmp(stock_smp_ipi_name(StockIpiNotAccepted),"APIC DISABLED"));
    return 0;
}

/* §5.8: between an accepted INIT and its application the target is in the
 * INIT state for every later message, whatever its model still holds. */
static int pending_init(void)
{
    CHECK(machine(3));
    CHECK(send(0,Init|Assert,DEST(1))==StockIpiDelivered);
    CHECK(m.apic[1].svr==0x1ff && m.apic[1].ldr==DEST(2)); /* still the old model */
    snapshot();
    CHECK(send(0,Fixed|0x40,DEST(1))==StockIpiNotAccepted && untouched() && changed_is(0));
    /* It is no lowest-priority candidate and no focus. */
    m.apic[1].irr[0x40>>5]|=1u<<(0x40&31); m.apic[0].tpr=0xf0; m.apic[2].tpr=0xf0;
    CHECK(send(0,Lowest|Logical|0x40,DEST(7))==StockIpiDelivered && changed_is(4));
    /* Its DFR reads as the reset value, the flat model: a lowest-priority
     * broadcast that finds only it in that model is refused as disabled, not
     * as a cluster-model message. */
    m.apic[0].dfr=m.apic[2].dfr=m.apic[1].dfr=0x0fffffffu;
    CHECK(send(0,Lowest|Logical|0x40,DEST(0xff))==StockIpiNotAccepted && changed_is(0));
    m.apic[0].dfr=m.apic[2].dfr=m.apic[1].dfr=0xffffffffu;
    /* Its logical id reads as the reset value: only FFh reaches it. */
    CHECK(send(0,Fixed|Logical|0x41,DEST(2))==StockIpiNoTarget);
    CHECK(send(0,Nmi|Logical,DEST(0xff))==StockIpiDelivered && m.apic[1].nmi==1 && changed_is(7));
    /* NMI is latched for after the start; STARTUP is accepted. */
    m.apic[1].nmi=0;
    CHECK(send(0,Nmi,DEST(1))==StockIpiDelivered && m.apic[1].nmi==1 && changed_is(2));
    CHECK(send(0,Sipi|0x08,DEST(1))==StockIpiDelivered && m.vcpu[1].startup_req && m.vcpu[1].startup_vector==0x08 &&
          m.vcpu[1].init_req);
    return 0;
}

static int register_state(void)
{
    static uint8_t vmcb[4096]; uint64_t frame[14];
    memset(vmcb,0xee,sizeof vmcb); memset(frame,0xee,sizeof frame);
    stock_smp_put64(vmcb,0x558,UINT64_C(0xe0010033));   /* PG, CD, NW, WP... */
    stock_smp_put64(vmcb,0x600,UINT64_C(0x1122334455667788)); /* STAR: an MSR, must survive */
    stock_smp_put32(vmcb,0x00c,0xdeadbeefu);            /* control area must survive */
    stock_smp_vmcb_init_state(vmcb,frame,0x00a40f41u);
    CHECK(stock_smp_get64(vmcb,0x578)==0xfff0 && stock_smp_get64(vmcb,0x418)==UINT64_C(0xffff0000) &&
          vmcb[0x410]==0x00 && vmcb[0x411]==0xf0 && vmcb[0x412]==0x9b && stock_smp_get64(vmcb,0x414)%0x100000000ull==0xffff);
    CHECK(stock_smp_get64(vmcb,0x558)==UINT64_C(0x60000010) && stock_smp_get64(vmcb,0x4d0)==0x1000 &&
          stock_smp_get64(vmcb,0x548)==0 && stock_smp_get64(vmcb,0x550)==0 && stock_smp_get64(vmcb,0x570)==2);
    CHECK(stock_smp_get64(vmcb,0x560)==0x400 && stock_smp_get64(vmcb,0x568)==UINT64_C(0xffff0ff0) &&
          stock_smp_get64(vmcb,0x5f8)==0 && stock_smp_get64(vmcb,0x5d8)==0 && vmcb[0x4cb]==0);
    CHECK(vmcb[0x432]==0x93 && stock_smp_get64(vmcb,0x438)==0 && vmcb[0x472]==0x82 && vmcb[0x492]==0x8b &&
          stock_smp_get64(vmcb,0x488)==0 && stock_smp_get64(vmcb,0x484)%0x100000000ull==0xffff);
    CHECK(stock_smp_get64(vmcb,0x600)==UINT64_C(0x1122334455667788) && vmcb[0x00c]==0xef && vmcb[0x00f]==0xde);
    CHECK(frame[2]==0x00a40f41u && frame[0]==0 && frame[1]==0 && frame[13]==0);
    stock_smp_vmcb_sipi_state(vmcb,0x9f);
    CHECK(stock_smp_get64(vmcb,0x578)==0 && stock_smp_get64(vmcb,0x418)==0x9f000 && vmcb[0x410]==0x00 && vmcb[0x411]==0x9f &&
          vmcb[0x412]==0x9b && stock_smp_get64(vmcb,0x558)==UINT64_C(0x60000010));
    return 0;
}

/* ---- Differential test against stock_apic_mmio() for one vCPU ---- */
typedef struct {
    const char *name, *manual;
    int (*applies)(const StockXapic *model, uint32_t low, uint32_t high);
    /* the difference itself: the present code set this IRR bit, the router
     * did not; everything else is equal */
    unsigned long seen;
} Difference;

static int disabled_fixed_or_lowest(const StockXapic *a, uint32_t low, uint32_t high)
{
    const unsigned type=(low>>8)&7u, vec=low&0xffu;
    return !(a->svr&StockApicEnable) && type<=1u && vec>=16u && stock_apic_icr_self(a,low,high);
}

/* Every accepted difference between the router and the present code. An entry
 * that no case produces fails the test. */
static Difference differences[]={
    { "software-disabled local APIC: fixed or lowest priority to itself is not accepted",
      "APM vol. 2 (24593 Rev. 3.46) 16.3.1, physical p. 1123: with APIC_SW_EN clear, \"Further fixed, "
      "lowest-priority, and ExtInt interrupts are not accepted.\" The present code sets the IRR bit.",
      disabled_fixed_or_lowest, 0 },
};

static int differential(unsigned long *cases_out)
{
    static const uint32_t dests[]={0,1,2,3,0x10,0x11,0x21,0x80,0xfe,0xff};
    static const uint32_t vectors[]={0,15,16,0x40,0xff};
    static const uint32_t svrs[]={0xff,0x1ff}, dfrs[]={0xffffffffu,0x0fffffffu,0x5fffffffu};
    static const uint32_t ldrs[]={0,0x01,0x11,0x80,0xff};
    unsigned long cases=0, with_effect=0;
    for (unsigned sv=0;sv<2;++sv) for (unsigned df=0;df<3;++df) for (unsigned ld=0;ld<5;++ld)
    for (unsigned type=0;type<8;++type) for (unsigned sh=0;sh<4;++sh) for (unsigned dm=0;dm<2;++dm)
    for (unsigned lt=0;lt<4;++lt) for (unsigned de=0;de<10;++de) for (unsigned ve=0;ve<5;++ve) {
        const uint32_t low=vectors[ve]|type<<8|(dm?Logical:0)|((lt&1)?Assert:0)|((lt&2)?Level:0)|sh<<18;
        const uint32_t high=DEST(dests[de]);
        StockXapic start=cold, old, routed;
        start.svr=svrs[sv]; start.dfr=dfrs[df]; start.ldr=DEST(ldrs[ld]);
        old=start; routed=start;
        uint32_t v=high;
        CHECK(stock_apic_mmio(&old,0,STOCK_APIC_BASE+0x310,4,0,&v));
        v=low;
        CHECK(stock_apic_mmio(&old,0,STOCK_APIC_BASE+0x300,4,0,&v));
        /* The ICR registers are the MMIO handler's; the router takes the values. */
        routed.icr_low=low; routed.icr_high=high;
        StockSmpIpi s; StockSmpIpiVcpu one; StockXapic *list[1]={&routed}; uint32_t changed=0;
        CHECK(stock_smp_ipi_cold(&s,1,&one,list));
        const StockIpiVerdict verdict=stock_smp_ipi_send(&s,0,low,high,&changed);
        /* The router's other outputs never act on a single vCPU. */
        CHECK(!one.init_req && !one.startup_req && one.life==StockVcpuStarted);
        ++cases;
        if (memcmp(&start,&routed,sizeof start)) ++with_effect;
        /* The router names the vCPU as changed exactly when it set a request
         * in its model. */
        CHECK((changed==1u)==(memcmp(start.irr,routed.irr,sizeof start.irr) || start.nmi!=routed.nmi));
        CHECK(changed<=1u);
        if (!memcmp(&old,&routed,sizeof old)) continue;
        int explained=0;
        for (unsigned d=0;d<sizeof differences/sizeof differences[0];++d)
            if (differences[d].applies(&start,low,high)) {
                StockXapic expect=old;
                expect.irr[vectors[ve]>>5]&=~(1u<<(vectors[ve]&31));
                if (!memcmp(&expect,&routed,sizeof expect) && verdict==StockIpiNotAccepted) {
                    ++differences[d].seen; explained=1;
                }
            }
        if (!explained) {
            fprintf(stderr,"unlisted difference: svr=%x dfr=%x ldr=%x icr=%08x:%08x verdict=%s\n",
                    start.svr,start.dfr,start.ldr,high,low,stock_smp_ipi_name(verdict));
            return 1;
        }
    }
    for (unsigned d=0;d<sizeof differences/sizeof differences[0];++d) CHECK(differences[d].seen);
    CHECK(cases==2ul*3*5*8*4*2*4*10*5 && with_effect>1000);
    *cases_out=cases;
    return 0;
}

int main(void)
{
    unsigned long cases=0;
    if (start_and_fixed() || lowest_priority_arbitration() || lowest_priority_modes() || shorthands() ||
        init_to_bsp() || many_vcpus() || disabled_target() || pending_init() || register_state() ||
        differential(&cases)) return 1;
    printf("stock SMP IPI: INIT/SIPI start (INIT only requested), arbitration, lowest priority and shorthands "
           "by the manual, INIT TO BSP, 255 vCPUs, disabled and INIT-pending targets, register state, "
           "%lu one-vCPU cases against the present ICR code with %u listed difference: PASS\n",
           cases,(unsigned)(sizeof differences/sizeof differences[0]));
    return 0;
}
