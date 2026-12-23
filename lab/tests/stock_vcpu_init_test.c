/* Host check of INIT and STARTUP of a vCPU (firmware/stock_vcpu_start.h).
 *
 * The test is the run loop of the target vCPU, in its order: the entry
 * decision (stock_event_enter) with the firmware's per-entry gate, the
 * booking of the exit (stock_event_exited), then stock_vcpu_start(). The
 * messages go through the firmware's router (stock_smp_ipi_send) from
 * vCPU 0. No guest instruction runs: what the processor does between VMRUN
 * and #VMEXIT is written into the VMCB by the test.
 *
 * Needs the staged build inputs (see the harness). From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_vcpu_init_test.c
 */
#include "stock_vcpu_harness.h"
#include "../../firmware/stock_vcpu_start.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
/* A stop name of the event layer or of the per-entry gate; null is none. */
#define RUNS(e) do { const char *stop_=(e); if (stop_) { fprintf(stderr,"line %d: %s\n",__LINE__,stop_); return 1; } } while (0)

enum { Vcpus=4, Vector=0x51, Sipi=0x9f };
enum { IcrNmi=0x4400, IcrInit=0x4500, IcrStartup=0x4600 }; /* message type with level assert, edge */
#define GP UINT64_C(0x80000b0d)
#define NMI UINT64_C(0x80000202)
#define DB UINT64_C(0x80000301)

static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page];
static StockArena *const arena=(StockArena *)arena_bytes; /* the control arena */
static _Alignas(4096) UINT8 target[EFI_PAGE_SIZE];        /* the target's VMCB: no arena page */
static UINT8 running[EFI_PAGE_SIZE];  /* the VMCB of a 64-bit guest, as the harness built it */
static StockVcpu v;                   /* the target */
static unsigned self;                 /* its number */
static UINT32 given;                  /* the SVM features machine() gave it */
static StockXapic other[Vcpus];       /* the models of the other vCPUs */
static StockSmpIpiVcpu record[Vcpus];
static StockSmpIpi router;
static const StockTlbCaps caps={0x8000,TRUE};

/* vCPU `index` running in 64-bit mode, its local APIC enabled, and the
 * others around it. */
static int machine(unsigned index, UINT32 features)
{
    static const StockXapic cold=STOCK_XAPIC_COLD;
    StockXapic *model[Vcpus];
    self=index; given=features;
    stock_cpuid_image.signature=0x00a40f41u; /* the machine's: RDX after INIT */
    memcpy(target,running,sizeof running);
    memset(w01_page(arena,Code),0xa5,14*8);
    stock_vcpu_cold_first(&v,arena);
    v.vmcb=target;
    stock_vcpu_apic_cold(&v.apic,index);
    v.apic.svr=0x1ff;
    stock_event_init(&v.events,features);
    for (unsigned i=0;i<Vcpus;++i) { other[i]=cold; other[i].svr=0x1ff; model[i]=i==index ? &v.apic : &other[i]; }
    if (!stock_smp_ipi_cold(&router,Vcpus,record,model)) return 0;
    record[index].life=StockVcpuStarted;
    return 1;
}
static void send(unsigned low) { stock_smp_ipi_send(&router,0,low,(UINT32)self<<24,0); }
/* The target's step. Before an INIT is applied, every byte of its APIC model
 * but the NMI latch, which INIT keeps, is made unlike the reset value, so
 * that a register the INIT leaves standing is seen. */
static void step_b(void)
{
    if (record[self].init_req) {
        const uint32_t nmi=v.apic.nmi;
        memset(&v.apic,0xa5,sizeof v.apic);
        v.apic.nmi=nmi;
        for (unsigned i=0;i<4;++i) harness_dr[i]=0x1000+i;
    }
    stock_vcpu_start(&v,&record[self],self,&caps);
}
static void request(unsigned vector) { v.apic.irr[vector>>5]|=UINT32_C(1)<<(vector&31); }
static int in_service(unsigned vector) { return (v.apic.isr[vector>>5]>>(vector&31))&1; }
static const char *enter(void)
{
    const char *stop=stock_event_enter(&v.events,v.vmcb,&v.apic);
    if (stop) return stop;
    return stock_cpu_controls_ready(v.vmcb,arena,HarnessVector5,&v.events) ? 0 : "CPU CONTROLS CHANGED";
}
/* The #VMEXIT and its booking; `cut` is EXITINTINFO. */
static const char *booked(UINT64 cut)
{
    UINT8 *vmcb=v.vmcb;
    FIELD(UINT64,0x88)=cut;
    FIELD(UINT8,TlbControl)=0;
    return stock_event_exited(&v.events,vmcb,&v.apic);
}

/* The model after reset, with the NMI latch `nmi`, field by field. */
static int model_cold(int nmi)
{
    StockXapic want;
    memset(&want,0,sizeof want);
    want.svr=0xff; want.lvt=0x10000; want.dfr=0xffffffffu; want.nmi=(uint32_t)nmi;
    want.lvt0=want.lvt1=0x10000; want.lvlt[3]=want.lvlt[4]=want.lvlt[7]=0x10000; /* 350h, 360h; 330h, 340h, 370h */
    want.id=self;
    CHECK(!memcmp(&v.apic,&want,sizeof want));
    return 0;
}
/* A segment register of the state-save area. */
static int segment(unsigned at, unsigned selector, unsigned attributes, unsigned limit, UINT64 base)
{
    UINT8 *vmcb=v.vmcb;
    return FIELD(UINT16,at)==selector && FIELD(UINT16,at+2)==attributes && FIELD(UINT32,at+4)==limit &&
           FIELD(UINT64,at+8)==base;
}
/* The processor state after INIT (Table 14-1) with CS and RIP as given:
 * F000h, FFFF0000h and FFF0h after INIT alone, the STARTUP values after it. */
static int processor_state(UINT16 cs, UINT64 cs_base, UINT64 rip, UINT64 cr0)
{
    UINT8 *vmcb=v.vmcb;
    CHECK(segment(Cs,cs,0x9b,0xffff,cs_base) && FIELD(UINT64,Rip)==rip);
    CHECK(segment(Es,0,0x93,0xffff,0) && segment(Ss,0,0x93,0xffff,0) && segment(Ds,0,0x93,0xffff,0));
    CHECK(segment(0x440,0,0x93,0xffff,0) && segment(0x450,0,0x93,0xffff,0));
    CHECK(segment(0x460,0,0,0xffff,0) && segment(0x470,0,0x82,0xffff,0));
    CHECK(segment(0x480,0,0,0xffff,0) && segment(0x490,0,0x83,0xffff,0));
    CHECK(FIELD(UINT64,Cr0)==cr0 && !FIELD(UINT64,Cr3) && !FIELD(UINT64,Cr4) && !FIELD(UINT64,0x640));
    CHECK(FIELD(UINT64,GuestEfer)==SVME && FIELD(UINT64,Flags)==2 && !FIELD(UINT8,0x4cb));
    CHECK(FIELD(UINT64,Dr6)==0xffff0ff0u && FIELD(UINT64,Dr7)==0x400);
    CHECK(!FIELD(UINT64,Rax) && !FIELD(UINT64,Rsp));
    for (unsigned i=0;i<14;++i) CHECK(v.frame[i]==(i==2 ? 0x00a40f41u : 0u));
    return 0;
}
/* Everything an applied INIT leaves, the NMI latch given. */
static int init_applied(int nmi)
{
    UINT8 *vmcb=v.vmcb;
    StockEvents fresh;
    CHECK(!model_cold(nmi));
    stock_event_init(&fresh,given);
    CHECK(!memcmp(&v.events,&fresh,sizeof fresh));
    CHECK(FIELD(UINT32,Exceptions)==STOCK_POLICY_VECTOR2);
    CHECK(FIELD(UINT64,IntControl)==StockEvtVIntrMasking && !FIELD(UINT64,0xa8) && !FIELD(UINT64,0x68));
    CHECK(FIELD(UINT8,TlbControl)==StockTlbAsid);
    CHECK(!v.halted && !record[self].init_req && record[self].life==StockVcpuWaitSipi);
    for (unsigned i=0;i<4;++i) CHECK(!harness_dr[i]); /* DR0-DR3: Table 14-1, p. 966 */
    CHECK(!processor_state(0xf000,0xffff0000ull,0xfff0,0x10));
    return 0;
}
/* STARTUP after it, and the first entry. STARTUP leaves CR0 as it was. */
static int started(unsigned vector)
{
    UINT8 *vmcb=v.vmcb;
    const UINT64 cr0=FIELD(UINT64,Cr0);
    send(IcrStartup|vector);
    CHECK(record[self].startup_req);
    step_b();
    CHECK(!record[self].startup_req && record[self].life==StockVcpuStarted);
    CHECK(!processor_state((UINT16)(vector<<8),(UINT64)vector<<12,0,cr0));
    RUNS(enter());
    return 0;
}

/* The guest took an offered vector while it ran; the sender's INIT arrives
 * before the exit is booked. */
static int taken_offer(void)
{
    CHECK(machine(1,HARNESS_FEATURES));
    UINT8 *vmcb=v.vmcb;
    request(Vector); v.apic.tpr=0x50;
    RUNS(enter());
    CHECK(v.events.deferred && v.events.offered==Vector);
    FIELD(UINT32,IntControl)&=~(UINT32)StockEvtVIrq; /* CR8 dropped and the processor took it */
    send(IcrInit);
    send(IcrNmi);
    CHECK(record[1].init_req);
    RUNS(booked(0));
    CHECK(in_service(Vector));
    step_b();
    CHECK(!init_applied(1));
    CHECK(!started(Sipi));
    CHECK(FIELD(UINT64,0xa8)==NMI && !(FIELD(UINT32,IntControl)&StockEvtVIrq));
    return 0;
}

/* What the event layer holds when the INIT is applied, and nothing of it
 * reaches the started vCPU. */
static int events_dropped(void)
{
    UINT8 *vmcb;
    /* A vector armed in V_IRQ and one offered, neither taken; a window. */
    for (unsigned shape=0;shape<3;++shape) {
        CHECK(machine(1,HARNESS_FEATURES)); vmcb=v.vmcb;
        request(Vector);
        if (shape==1) v.apic.tpr=0x50;
        if (shape==2) FIELD(UINT64,Flags)=2;
        RUNS(enter());
        CHECK(FIELD(UINT32,IntControl)&StockEvtVIrq);
        RUNS(booked(0));
        send(IcrInit); step_b();
        CHECK(!init_applied(0));
        CHECK(!started(Sipi));
        CHECK(!(FIELD(UINT32,IntControl)&StockEvtVIrq) && !FIELD(UINT64,0xa8));
    }
    /* An exception queued by the exit's handler. */
    CHECK(machine(1,HARNESS_FEATURES)); vmcb=v.vmcb;
    RUNS(enter()); RUNS(booked(0));
    FIELD(UINT64,ExitCode)=0x4d;
    CHECK(!stock_exit_inject(vmcb,13,1,0,&v.events,&v.apic));
    CHECK(v.events.queued==GP && FIELD(UINT32,Exceptions)==STOCK_POLICY_VECTOR2);
    send(IcrInit); step_b();
    CHECK(!init_applied(0));
    CHECK(!started(Sipi));
    CHECK(!FIELD(UINT64,0xa8));
    /* The same exception submitted by an entry that was given up. */
    CHECK(machine(1,HARNESS_FEATURES)); vmcb=v.vmcb;
    v.events.queued=GP;
    RUNS(enter());
    CHECK(v.events.submitted==GP);
    send(IcrInit); step_b();
    CHECK(!init_applied(0));
    CHECK(!started(Sipi));
    CHECK(!FIELD(UINT64,0xa8));
    /* A delivery the kick exit cut short is booked first, then dropped. */
    CHECK(machine(1,HARNESS_FEATURES)); vmcb=v.vmcb;
    request(Vector);
    RUNS(enter());
    FIELD(UINT32,IntControl)&=~(UINT32)StockEvtVIrq;
    send(IcrInit);
    RUNS(booked(UINT64_C(0x80000000)|Vector));
    CHECK(v.events.queued);
    step_b();
    CHECK(!init_applied(0));
    CHECK(!started(Sipi));
    CHECK(!FIELD(UINT64,0xa8));
    return 0;
}

/* The single-step #DB that a completed instruction left due, queued or
 * submitted by an entry that was given up, with TF still set and a shadow
 * open: none of the three reaches the started vCPU, also when one pass applies
 * the INIT and the STARTUP. */
static int step_dropped(void)
{
    for (unsigned shape=0;shape<4;++shape) {
        const int given_up=shape&1, one_pass=shape>>1;
        CHECK(machine(1,HARNESS_FEATURES));
        UINT8 *vmcb=v.vmcb;
        RUNS(enter()); RUNS(booked(0));
        FIELD(UINT64,Flags)|=0x100;
        CHECK(!stock_event_insn_done(&v.events,vmcb,FIELD(UINT64,Rip)+2,0));
        CHECK(v.events.queued==DB && (FIELD(UINT64,Dr6)&0x4000));
        if (given_up) { RUNS(enter()); CHECK(v.events.submitted==DB && FIELD(UINT64,0xa8)==DB); }
        FIELD(UINT32,0x68)=1;
        send(IcrInit);
        if (one_pass) {
            send(IcrStartup|(unsigned)Sipi);
            step_b();
            CHECK(!processor_state(Sipi<<8,(UINT64)Sipi<<12,0,FIELD(UINT64,Cr0)));
            RUNS(enter());
        } else {
            step_b();
            CHECK(!init_applied(0));
            CHECK(!started(Sipi));
        }
        CHECK(!v.events.queued && !v.events.submitted && !FIELD(UINT64,0xa8) && !FIELD(UINT32,0x68));
    }
    return 0;
}

/* An NMI no handler has seen is held over the INIT and delivered after the
 * STARTUP, wherever it was. */
static int nmi_held(void)
{
    UINT8 *vmcb;
    enum { Model, Pending, Queued, Submitted, Virtual, Places };
    for (unsigned place=0;place<Places;++place) {
        const UINT32 features=HARNESS_FEATURES|(place==Virtual ? (UINT32)StockEvtCpuVNmi : 0u);
        CHECK(machine(1,features)); vmcb=v.vmcb;
        switch (place) {
        case Model: break; /* the message below */
        case Pending: stock_event_raise_nmi(&v.events); break;
        case Queued: stock_event_raise_nmi(&v.events); RUNS(enter()); RUNS(booked(NMI)); CHECK(v.events.queued==NMI); break;
        case Submitted: stock_event_raise_nmi(&v.events); RUNS(enter()); CHECK(v.events.submitted==NMI); break;
        default:
            stock_event_raise_nmi(&v.events); RUNS(enter()); RUNS(booked(0));
            CHECK((FIELD(UINT32,IntControl)&StockEvtVNmi) && !v.events.nmi_pending);
        }
        send(IcrInit);
        if (place==Model) send(IcrNmi);
        step_b();
        CHECK(!init_applied(1));
        CHECK(!started(Sipi));
        if (place==Virtual) CHECK(FIELD(UINT32,IntControl)&StockEvtVNmi);
        else CHECK(FIELD(UINT64,0xa8)==NMI);
    }
    /* An NMI that arrives while the INIT state waits for STARTUP. */
    CHECK(machine(1,HARNESS_FEATURES)); vmcb=v.vmcb;
    send(IcrInit); step_b();
    CHECK(!init_applied(0));
    send(IcrNmi);
    CHECK(!started(Sipi));
    CHECK(FIELD(UINT64,0xa8)==NMI);
    /* One whose handler runs is delivered: not latched again, and its
     * blocking ends with the INIT. With vNMI the mask is the blocking. */
    for (unsigned vnmi=0;vnmi<2;++vnmi) {
        CHECK(machine(1,HARNESS_FEATURES|(vnmi ? (UINT32)StockEvtCpuVNmi : 0u))); vmcb=v.vmcb;
        stock_event_raise_nmi(&v.events);
        RUNS(enter());
        if (vnmi) FIELD(UINT32,IntControl)=(FIELD(UINT32,IntControl)&~(UINT32)StockEvtVNmi)|StockEvtVNmiMask;
        RUNS(booked(0));
        CHECK(v.events.nmi_blocked);
        send(IcrInit); step_b();
        CHECK(!init_applied(0));
        CHECK(!started(Sipi));
        CHECK(!FIELD(UINT64,0xa8) && !(FIELD(UINT32,IntControl)&StockEvtVNmi));
    }
    /* A second NMI behind a running vNMI handler: V_NMI and V_NMI_MASK are both
     * set at the INIT, and the second one is held. */
    CHECK(machine(1,HARNESS_FEATURES|(UINT32)StockEvtCpuVNmi)); vmcb=v.vmcb;
    stock_event_raise_nmi(&v.events);
    RUNS(enter());
    FIELD(UINT32,IntControl)=(FIELD(UINT32,IntControl)&~(UINT32)StockEvtVNmi)|StockEvtVNmiMask;
    RUNS(booked(0));
    stock_event_raise_nmi(&v.events);
    RUNS(enter()); RUNS(booked(0));
    CHECK((FIELD(UINT32,IntControl)&(StockEvtVNmi|StockEvtVNmiMask))==(StockEvtVNmi|StockEvtVNmiMask));
    send(IcrInit); step_b();
    CHECK(!init_applied(1));
    CHECK(!started(Sipi));
    CHECK((FIELD(UINT32,IntControl)&(StockEvtVNmi|StockEvtVNmiMask))==StockEvtVNmi);
    /* An NMI held over an INIT and a STARTUP that one pass applies. */
    CHECK(machine(1,HARNESS_FEATURES)); vmcb=v.vmcb;
    send(IcrNmi); send(IcrInit); send(IcrStartup|(unsigned)Sipi);
    CHECK(record[1].init_req && record[1].startup_req);
    step_b();
    CHECK(record[1].life==StockVcpuStarted);
    RUNS(enter());
    CHECK(FIELD(UINT64,0xa8)==NMI);
    return 0;
}

/* What the record keeps and what it forgets, CR0.CD and NW, and the flush. */
static int kept_and_cleared(void)
{
    CHECK(machine(1,HARNESS_FEATURES));
    UINT8 *vmcb=v.vmcb;
    static StockMsrBank msr;
    memset(&v.msr,0,sizeof v.msr);
    for (unsigned i=0;i<sizeof(v.msr.slot)/sizeof(v.msr.slot[0]);++i) v.msr.slot[i]=0x1000+i;
    msr=v.msr;
    v.halted=1; v.npf_retry.pending=1; v.last_ep=0x5000; v.rep=3; v.run.entries=77;
    FIELD(UINT64,Cr0)=0xe0000011u; FIELD(UINT64,Pat)=0x0101010101010101ull; FIELD(UINT64,0x600)=0x1234;
    FIELD(UINT32,0x68)=1; FIELD(UINT64,0x640)=0x2000;
    /* LSTAR, CSTAR, SFMASK, KernelGsBase and the SYSENTER MSRs; the nested
     * table root and the TSC offset. */
    for (unsigned at=0x608;at<=0x638;at+=8) FIELD(UINT64,at)=0x7000+at;
    FIELD(UINT64,NestedCr3)=0x3000; FIELD(UINT64,0x50)=0x4000;
    send(IcrInit); step_b();
    CHECK(!v.halted && !v.npf_retry.pending && !v.last_ep && !v.rep);
    CHECK(!memcmp(&v.msr,&msr,sizeof msr) && v.run.entries==77);
    CHECK(FIELD(UINT64,Cr0)==0x60000010u && FIELD(UINT64,Pat)==0x0101010101010101ull && FIELD(UINT64,0x600)==0x1234);
    CHECK(!FIELD(UINT32,0x68) && !FIELD(UINT64,0x640));
    for (unsigned at=0x608;at<=0x638;at+=8) CHECK(FIELD(UINT64,at)==0x7000+at);
    CHECK(FIELD(UINT64,NestedCr3)==0x3000 && FIELD(UINT64,0x50)==0x4000);
    CHECK(FIELD(UINT8,TlbControl)==StockTlbAsid);
    /* Without FlushByAsid the command is "flush everything", and one that is
     * pending is not narrowed. */
    CHECK(machine(1,HARNESS_FEATURES));
    { static const StockTlbCaps plain={0x8000,FALSE};
      send(IcrInit); stock_vcpu_start(&v,&record[1],1,&plain);
      CHECK(FIELD(UINT8,TlbControl)==StockTlbAll);
      send(IcrInit); step_b();
      CHECK(FIELD(UINT8,TlbControl)==StockTlbAll); }
    return 0;
}

/* INIT and STARTUP in one pass; a STARTUP without INIT. */
static int startup(void)
{
    static UINT8 page[EFI_PAGE_SIZE];
    static StockVcpu was;
    static UINT64 bank[14];
    CHECK(machine(1,HARNESS_FEATURES));
    send(IcrInit); send(IcrStartup|(unsigned)Sipi);
    CHECK(record[1].init_req && record[1].startup_req);
    step_b();
    CHECK(!record[1].init_req && !record[1].startup_req && record[1].life==StockVcpuStarted);
    CHECK(!processor_state(Sipi<<8,(UINT64)Sipi<<12,0,0x10) && !model_cold(0));
    RUNS(enter());
    /* A running vCPU: the second STARTUP of the usual sequence, and one that
     * no INIT preceded. The guest has moved on from the start address.
     * Nothing is written. */
    RUNS(booked(0));
    { UINT8 *vmcb=v.vmcb; FIELD(UINT16,Cs)=0x2000; FIELD(UINT64,Cs+8)=0x20000; FIELD(UINT64,Rip)=0x1234; }
    request(Vector); v.halted=1;
    memcpy(page,v.vmcb,sizeof page); was=v; memcpy(bank,v.frame,sizeof bank);
    send(IcrStartup|0x12);
    step_b();
    CHECK(!memcmp(page,v.vmcb,sizeof page) && !memcmp(&was,&v,sizeof v) && !memcmp(bank,v.frame,sizeof bank));
    CHECK(record[1].life==StockVcpuStarted && !record[1].startup_req);
    return 0;
}

/* vCPU k >= 1 before its first entry, from storage that holds A5h. */
static int cold_waiting(void)
{
    static _Alignas(4096) UINT8 own[EFI_PAGE_SIZE];
    static UINT64 bank[14];
    static _Alignas(4096) StockXstatePair pair;
    static UINT8 control[Es];
    UINT8 *vmcb=own;
    CHECK(machine(3,HARNESS_FEATURES));
    memset(own,0xa5,sizeof own); memset(bank,0xa5,sizeof bank); memset(&pair,0xa5,sizeof pair);
    memset(&v,0xa5,sizeof v);
    memset(vmcb,0,Es); /* the caller's control area */
    FIELD(UINT64,IopmPa)=(UINTN)w01_page(arena,Iopm); FIELD(UINT64,MsrpmPa)=(UINTN)w01_page(arena,Msrpm);
    FIELD(UINT64,NpEnable)=1; FIELD(UINT32,Asid)=1; FIELD(UINT32,IntControl)=1u<<24; FIELD(UINT8,TlbControl)=1;
    CHECK(stock_cpu_controls(vmcb,arena,HarnessVector5));
    memcpy(control,vmcb,sizeof control);
    /* The first processor does this for another one: its own DR0-DR3 stay. */
    for (unsigned i=0;i<4;++i) harness_dr[i]=0x1000+i;
    stock_cpuid_image.signature=0x00a40f41u;
    stock_vcpu_cold_waiting(&v,vmcb,bank,&pair,3);
    for (unsigned i=0;i<4;++i) CHECK(harness_dr[i]==0x1000+i);

    { static StockVcpu want; static StockXapic model;
      memset(&want,0,sizeof want); want.vmcb=vmcb; want.frame=bank;
      stock_vcpu_apic_cold(&model,3); want.apic=model;
      want.index=3;
      CHECK(!memcmp(&v,&want,sizeof want)); }
    CHECK(!model_cold(0));
    CHECK(!memcmp(control,vmcb,sizeof control));
    CHECK(!processor_state(0xf000,0xffff0000ull,0xfff0,0x60000010u));
    CHECK(FIELD(UINT64,Pat)==0x0007040600070406ull);
    /* KernelGsBase and the SYSENTER MSRs. */
    CHECK(!FIELD(UINT64,0x600) && !FIELD(UINT64,0x620) && !FIELD(UINT64,0x628) && !FIELD(UINT64,0x630) && !FIELD(UINT64,0x638));
    CHECK(pair.guest.legacy.cw==0x40 && pair.guest.legacy.tw==0xff && pair.guest.legacy.mx==0x1f80 && pair.guest.present==3);
    /* Its first STARTUP, as the router's cold state has it waiting. */
    record[3].life=StockVcpuWaitSipi;
    stock_event_init(&v.events,HARNESS_FEATURES);
    CHECK(!started(Sipi));
    CHECK(!FIELD(UINT64,0xa8));
    return 0;
}

/* An INIT leaves the APIC ID of the vCPU, not that of vCPU 0, and the five
 * local vectors 330h-370h masked, as after reset. */
static int apic_id(void)
{
    uint32_t value=0;
    CHECK(machine(3,HARNESS_FEATURES));
    send(IcrInit); step_b();
    CHECK(stock_apic_mmio(&v.apic,0,STOCK_APIC_BASE+0x20,4,1,&value) && value==3u<<24);
    for (unsigned reg=0x330;reg<=0x370;reg+=0x10)
        CHECK(stock_apic_mmio(&v.apic,0,STOCK_APIC_BASE+reg,4,1,&value) && value==0x10000);
    return 0;
}

int main(void)
{
    CHECK(!harness_arena_cold(running,arena));
    CHECK(!taken_offer());
    CHECK(!events_dropped());
    CHECK(!step_dropped());
    CHECK(!nmi_held());
    CHECK(!kept_and_cleared());
    CHECK(!startup());
    CHECK(!cold_waiting());
    CHECK(!apic_id());
    CHECK(harness_poison_kept(arena));
    puts("stock vcpu init: INIT after the booked exit, every held event dropped, NMI latch kept, record settled and MSRs kept, flush requested, STARTUP state, STARTUP alone ignored, cold waiting vCPU: PASS");
    return 0;
}
