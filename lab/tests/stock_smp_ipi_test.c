/** @file Host control for guest IPI routing and the INIT/SIPI start state
 * machine of a multi-vCPU guest. No VMCB is executed and no physical APIC
 * is touched; the VMCB here is a plain 4 KiB buffer. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_smp_ipi.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

enum { Fixed=0, Lowest=1<<8, Smi=2<<8, Nmi=4<<8, Init=5<<8, Sipi=6<<8, ExtInt=7<<8,
       Logical=1<<11, Assert=1<<14, Level=1<<15, Self=1<<18, AllIncl=2<<18, AllExcl=3<<18 };
#define DEST(id) ((uint32_t)(id)<<24)
static int irr(const StockXapic *a, unsigned v) { return (a->irr[v>>5]>>(v&31))&1; }

int main(void)
{
    static const StockXapic cold=STOCK_XAPIC_COLD;
    StockXapic lapic[3]={cold,cold,cold};
    StockXapic *list[STOCK_SMP_MAX_VCPUS+1]={&lapic[0],&lapic[1],&lapic[2]};
    StockSmpIpi s, before; uint32_t t=0;
    memset(&s,0xa5,sizeof s); before=s;
    CHECK(!stock_smp_ipi_cold(&s,0,list) && !stock_smp_ipi_cold(&s,STOCK_SMP_MAX_VCPUS+1,list));
    CHECK(!stock_smp_ipi_cold(&s,4,list) && !memcmp(&s,&before,sizeof s)); /* fourth LAPIC missing */
    CHECK(stock_smp_ipi_cold(&s,2,list) && s.count==2);
    CHECK(s.start[0]==StockVcpuStarted && s.start[1]==StockVcpuWaitSipi && s.start[2]==StockVcpuAbsent);
    lapic[0].svr=0x1ff;

    /* An IPI to a vCPU that does not exist is dropped by name, nothing changes. */
    before=s;
    CHECK(stock_smp_ipi_send(&s,0,Fixed|0x40,DEST(2),&t)==StockIpiNoTarget && !t);
    CHECK(stock_smp_ipi_send(&s,0,Sipi|0x10,DEST(5),&t)==StockIpiNoTarget && !t);
    CHECK(stock_smp_ipi_send(&s,0,Init|Assert,DEST(7),&t)==StockIpiNoTarget);
    CHECK(s.dropped==3 && s.sent==3 && !s.wake && !s.reset_pending && !s.startup_pending &&
          s.start[1]==before.start[1] && !irr(&lapic[0],0x40) && !irr(&lapic[1],0x40));
    CHECK(!strcmp(stock_smp_ipi_name(StockIpiNoTarget),"NO SUCH VCPU"));

    /* OVMF/Windows sequence: INIT (all excluding self), SIPI, SIPI. */
    CHECK(stock_smp_ipi_send(&s,0,Init|Assert|AllExcl,0,&t)==StockIpiDelivered && t==2);
    CHECK(s.reset_pending==2 && s.wake==2 && s.start[1]==StockVcpuWaitSipi && s.init_accepted==1);
    CHECK(stock_smp_ipi_send(&s,0,Init|Level|AllExcl,0,&t)==StockIpiDeassert && s.init_accepted==1);
    CHECK(stock_smp_ipi_send(&s,0,Sipi|AllExcl|0x9f,0,&t)==StockIpiDelivered && t==2);
    CHECK(s.start[1]==StockVcpuStarted && s.sipi_vector[1]==0x9f && s.startup_pending==2 && s.sipi_accepted==1);
    /* Second SIPI (different vector on purpose): ignored, first vector kept. */
    s.startup_pending=0; s.reset_pending=0; s.wake=0;
    CHECK(stock_smp_ipi_send(&s,0,Sipi|AllExcl|0x77,0,&t)==StockIpiSipiIgnored);
    CHECK(s.sipi_vector[1]==0x9f && !s.startup_pending && !s.wake && s.sipi_ignored==1 && s.sipi_accepted==1);
    /* SIPI to a running vCPU, by id and from the AP toward the BSP: ignored. */
    CHECK(stock_smp_ipi_send(&s,0,Sipi|0x12,DEST(1),&t)==StockIpiSipiIgnored && s.start[1]==StockVcpuStarted);
    CHECK(stock_smp_ipi_send(&s,1,Sipi|0x12,DEST(0),&t)==StockIpiSipiIgnored && s.start[0]==StockVcpuStarted);
    CHECK(stock_smp_ipi_send(&s,1,Sipi|Self|0x12,0,&t)==StockIpiSipiIgnored && !s.startup_pending);
    CHECK(s.sipi_ignored==3 && s.sipi_vector[0]==0 && s.sipi_vector[1]==0x9f);

    /* Fixed IPIs between vCPUs: refused while the target LAPIC is disabled. */
    CHECK(stock_smp_ipi_send(&s,0,Fixed|0xe1,DEST(1),&t)==StockIpiNotAccepted && !irr(&lapic[1],0xe1) && !s.wake);
    lapic[1].svr=0x1ff;
    CHECK(stock_smp_ipi_send(&s,0,Fixed|0xe1,DEST(1),&t)==StockIpiDelivered && t==2 && irr(&lapic[1],0xe1) &&
          !irr(&lapic[0],0xe1) && s.wake==2);
    CHECK(stock_smp_ipi_send(&s,1,Fixed|0x2f,DEST(0),&t)==StockIpiDelivered && irr(&lapic[0],0x2f) && s.wake==3);
    CHECK(stock_smp_ipi_send(&s,1,Fixed|Self|0x30,DEST(0),&t)==StockIpiDelivered && t==2 && irr(&lapic[1],0x30) && !irr(&lapic[0],0x30));
    CHECK(stock_smp_ipi_send(&s,1,Fixed|AllIncl|0x31,0,&t)==StockIpiDelivered && t==3 && irr(&lapic[0],0x31) && irr(&lapic[1],0x31));
    CHECK(stock_smp_ipi_send(&s,0,Fixed|0x32,DEST(0xff),&t)==StockIpiDelivered && t==3 && irr(&lapic[1],0x32));
    /* Illegal vector: sender latches a send error, nothing is delivered. */
    CHECK(stock_smp_ipi_send(&s,1,Fixed|0x0f,DEST(0),&t)==StockIpiBadVector && (lapic[1].errors&0x20) &&
          !lapic[0].errors && !irr(&lapic[0],0x0f));
    /* NMI IPI. */
    s.wake=0;
    CHECK(stock_smp_ipi_send(&s,0,Nmi,DEST(1),&t)==StockIpiDelivered && s.nmi_pending==2 && s.wake==2);
    /* Logical destinations: flat and cluster models, per-target DFR. */
    lapic[0].dfr=lapic[1].dfr=0xffffffffu; lapic[0].ldr=DEST(1); lapic[1].ldr=DEST(2);
    CHECK(stock_smp_ipi_targets(&s,0,Fixed|Logical|0x50,DEST(2))==2 && stock_smp_ipi_targets(&s,0,Logical,DEST(3))==3);
    CHECK(stock_smp_ipi_targets(&s,0,Logical,DEST(4))==0 && stock_smp_ipi_targets(&s,0,Logical,DEST(0xff))==3);
    CHECK(stock_smp_ipi_send(&s,0,Fixed|Logical|0x51,DEST(4),&t)==StockIpiNoTarget);
    lapic[0].dfr=lapic[1].dfr=0x0fffffffu; lapic[0].ldr=DEST(0x11); lapic[1].ldr=DEST(0x22);
    CHECK(stock_smp_ipi_targets(&s,0,Logical,DEST(0x21))==0 && stock_smp_ipi_targets(&s,0,Logical,DEST(0x22))==2 &&
          stock_smp_ipi_targets(&s,0,Logical,DEST(0x13))==1);
    /* Lowest priority: the enabled target with the lowest processor priority. */
    lapic[0].dfr=lapic[1].dfr=0xffffffffu; lapic[0].ldr=DEST(1); lapic[1].ldr=DEST(2);
    lapic[0].tpr=0x80; lapic[1].tpr=0x20;
    CHECK(stock_smp_ipi_send(&s,0,Lowest|Logical|0x60,DEST(3),&t)==StockIpiDelivered && irr(&lapic[1],0x60) && !irr(&lapic[0],0x60));
    lapic[1].tpr=0x90;
    CHECK(stock_smp_ipi_send(&s,1,Lowest|Logical|0x61,DEST(3),&t)==StockIpiDelivered && irr(&lapic[0],0x61) && !irr(&lapic[1],0x61));
    /* Message types that are not modelled are named, never absorbed. */
    before=s;
    CHECK(stock_smp_ipi_send(&s,0,Smi,DEST(1),&t)==StockIpiBadType && stock_smp_ipi_send(&s,0,ExtInt|0x20,DEST(1),&t)==StockIpiBadType);
    CHECK(s.dropped==before.dropped+2 && s.wake==before.wake && s.nmi_pending==before.nmi_pending);
    /* INIT that can only hit the sender or the guest BSP. */
    CHECK(stock_smp_ipi_send(&s,1,Init|Assert,DEST(1),&t)==StockIpiInitSelf && s.start[1]==StockVcpuStarted);
    CHECK(stock_smp_ipi_send(&s,1,Init|Assert|AllExcl,0,&t)==StockIpiInitBsp && s.start[0]==StockVcpuStarted && !s.reset_pending);
    /* INIT of a started AP: back to wait-for-SIPI, LAPIC cold, held NMI dropped. */
    lapic[1].irr[2]=0x10; s.nmi_pending=2;
    CHECK(stock_smp_ipi_send(&s,0,Init|Assert,DEST(1),&t)==StockIpiDelivered && s.start[1]==StockVcpuWaitSipi);
    CHECK(s.reset_pending==2 && !s.nmi_pending && !memcmp(&lapic[1],&cold,sizeof cold) && s.init_accepted==2);
    CHECK(stock_smp_ipi_send(&s,0,Sipi|0x08,DEST(1),&t)==StockIpiDelivered && s.sipi_vector[1]==0x08 && s.startup_pending==2);

    /* Register state: INIT then SIPI on an idle VMCB buffer. */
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
    puts("stock SMP IPI: INIT/SIPI start (second SIPI and SIPI to running vCPU ignored), fixed/NMI/logical/lowest routing, absent vCPU dropped by name, INIT+SIPI register state: PASS");
    return 0;
}
