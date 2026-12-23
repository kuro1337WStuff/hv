/** @file Host control for firmware/stock_event.h on an authored VMCB page.
 * No SVM, privileged instruction, media or VM: every "exit" below is a set
 * of VMCB fields written by this test, so it proves the software decisions
 * only, not what a processor reports.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_event_test.c */
#include <stdio.h>
#include <string.h>
#define HV_FORCED_EXIT 1 /* for the questions only that run loop asks: forced() */
#include "../../firmware/stock_event.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
#define FIXED3 0x7d4ec00fu /* any static vector with bits 4 and 20 clear */
#define FIXED0 (1u<<20)    /* any static CR vector with bits 8 and 24 clear */
static _Alignas(4096) uint8_t page[4096];
static uint8_t *const vmcb=page;
static StockEvents ev;
static StockXapic apic;

static void cold(uint32_t features)
{
    static const StockXapic reset=STOCK_XAPIC_COLD;
    memset(page,0,sizeof(page)); apic=reset; apic.svr=0x1ff;
    STOCK_EVT(uint32_t,StockEvtCrIntercepts)=FIXED0;
    STOCK_EVT(uint32_t,StockEvtIntercepts3)=FIXED3;
    STOCK_EVT(uint64_t,StockEvtIntCtl)=StockEvtVIntrMasking;
    STOCK_EVT(uint64_t,StockEvtCr0)=0x80000033u;
    STOCK_EVT(uint64_t,StockEvtRflags)=0x202; STOCK_EVT(uint64_t,StockEvtRip)=0x1000;
    stock_event_init(&ev,features);
}
static void request(unsigned v) { apic.irr[v>>5]|=UINT32_C(1)<<(v&31); }
static int in_service(unsigned v) { return (apic.isr[v>>5]>>(v&31))&1; }
static int requested(unsigned v) { return (apic.irr[v>>5]>>(v&31))&1; }
static uint64_t inj(void) { return STOCK_EVT(uint64_t,StockEvtInject); }
static uint64_t ctl(void) { return STOCK_EVT(uint64_t,StockEvtIntCtl); }
static uint32_t icpt(void) { return STOCK_EVT(uint32_t,StockEvtIntercepts3); }
static uint32_t cr(void) { return STOCK_EVT(uint32_t,StockEvtCrIntercepts); }
static int gate(void) { return stock_event_controls_legal(ctl(),icpt(),FIXED3); }
/* What VMRUN + #VMEXIT do to the fields this module reads. */
static void exit_with(uint64_t exitintinfo, uint64_t rip, int virq_taken)
{
    STOCK_EVT(uint64_t,StockEvtExitIntInfo)=exitintinfo;
    STOCK_EVT(uint64_t,StockEvtRip)=rip;
    if (virq_taken) STOCK_EVT(uint32_t,StockEvtIntCtl)&=~(uint32_t)StockEvtVIrq;
}
/* The processor's side of V_IRQ (APM vol. 2 §15.21.4): a virtual interrupt is taken when IF is
 * set, there is no interrupt shadow, and its priority is above V_TPR or V_IGN_TPR is set; V_IRQ
 * is cleared then. With the VINTR intercept it is a #VMEXIT instead (§15.21.6), which is not
 * this function. Returns the vector taken, or 0. The firmware has no such code: this is the
 * test's model. */
static unsigned cpu_takes(void)
{
    uint32_t c=STOCK_EVT(uint32_t,StockEvtIntCtl);
    if (!(c&StockEvtVIrq) || (!(c&StockEvtVIgnTpr) && ((c>>16)&0xfu)<=(c&StockEvtVTpr)) ||
        (STOCK_EVT(uint32_t,StockEvtIntercepts3)&StockEvtVintrIntercept) ||
        !(STOCK_EVT(uint64_t,StockEvtRflags)&0x200) || (STOCK_EVT(uint32_t,StockEvtShadow)&1)) return 0;
    STOCK_EVT(uint32_t,StockEvtIntCtl)=c&~(uint32_t)StockEvtVIrq;
    return STOCK_EVT(uint8_t,StockEvtIntVector);
}
/* A guest MOV to CR8 that is not intercepted: it changes V_TPR and nothing else (§15.21.2). */
static void guest_cr8(unsigned value) { STOCK_EVT(uint8_t,StockEvtIntCtl)=(uint8_t)(value&0xfu); }
/* Every entry must leave the control fields in a shape the per-entry gates admit, and intercept
 * CR8 writes exactly while the TPR sub-class is nonzero (never CR8 reads). */
static const char *run(void)
{
    const char *stop=stock_event_enter(&ev,vmcb,&apic);
    if (stop) return stop;
    if (!gate() || !stock_event_entry_legal(&ev,ctl(),icpt(),FIXED3) || !stock_event_cr_legal(&ev,cr(),FIXED0))
        return "GATE REJECTS ENTER";
    return cr()==(FIXED0|((apic.tpr&0xfu)?(uint32_t)StockEvtCr8WriteIntercept:0u)) ? 0 : "CR8 INTERCEPT";
}
static const char *left(void) { return stock_event_exited(&ev,vmcb,&apic); }
static uint64_t image(unsigned type, unsigned vector, int has_error, uint32_t error)
{
    uint64_t i=0; return stock_event_encode(type,vector,has_error,error,&i) ? i : 0;
}

/* No exception pushes an error code in real mode (CR0.PE = 0; §8.6), so EVENTINJ has neither EV
 * nor the code there, for a reflected exception and for a #DF made here. Protected mode has both,
 * virtual-8086 mode included: the board has no VME, so its exceptions go through the protected-mode IDT. */
static int real_mode(void)
{
    static const struct { uint64_t cr0; uint32_t flags; int real; } mode[]={
        {0x60000010u,2,1},{0x10u,2,1},{0x11u,2,0},{0x80000033u,2,0},{0x80000011u,0x20002,0}};
    for (unsigned m=0;m<sizeof(mode)/sizeof(mode[0]);++m) for (unsigned v=0;v<32;++v) {
        if (v==2 || v==3 || v==4) continue;                     /* the NMI; #BP and #OF have an nRIP to give */
        const int code=stock_event_has_error(v) && !mode[m].real;
        const uint64_t want=UINT64_C(0x80000300)|v|(code ? UINT64_C(0x800)|(v==8?0:UINT64_C(0x5a)<<32) : 0);
        cold(StockEvtCpuNrips); STOCK_EVT(uint64_t,StockEvtCr0)=mode[m].cr0; STOCK_EVT(uint64_t,StockEvtRflags)=mode[m].flags;
        exit_with(0,0x3000,0); CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,v,0x5a));
        CHECK(!run() && inj()==want && ev.submitted==want);
        /* Its delivery is cut: the same image again, once, at the same RIP. */
        exit_with(want,0x3000,0); CHECK(!left() && ev.queued==want && !run() && inj()==want);
        exit_with(0,0x4000,0); CHECK(!left() && !run() && !inj());
    }
    /* #GP during the delivery of a #GP. */
    cold(StockEvtCpuNrips); STOCK_EVT(uint64_t,StockEvtCr0)=0x10;
    exit_with(UINT64_C(0x8000030d),0x3000,0);
    CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,13,0) && !run() && inj()==UINT64_C(0x80000308));
    return 0;
}

/* The caller gives the entry up and decides again, with no VMRUN and no exit between: nothing
 * in the VMCB, the event state or the xAPIC may change. */
static int again(void)
{
    static uint8_t before[4096];
    static StockEvents events;
    static StockXapic model;
    memcpy(before,page,sizeof(page)); memcpy(&events,&ev,sizeof(ev)); memcpy(&model,&apic,sizeof(apic));
    for (unsigned n=0;n<3;++n)
        if (run() || memcmp(before,page,sizeof(page)) || memcmp(&events,&ev,sizeof(ev)) ||
            memcmp(&model,&apic,sizeof(apic))) return 0;
    return 1;
}

/* An entry given up after stock_event_enter(): an event no VMRUN has taken stays submitted. */
static int given_up(void)
{
    const uint64_t gp=UINT64_C(0x0000001880000b0d), nmi=UINT64_C(0x80000202);
    const uint32_t window=StockEvtVIntrMasking|StockEvtVIrq|StockEvtVIgnTpr|StockEvtVPrio;
    const char *stop;

    /* An NMI latched between the two calls: EVENTINJ and `submitted` are unchanged, the NMI is
     * pending and has its window, and it is delivered after the event it waited for. */
    cold(StockEvtCpuNrips); ev.queued=gp;
    CHECK(!run() && inj()==gp && ev.submitted==gp);
    apic.nmi=1;
    CHECK(!run() && inj()==gp && ev.submitted==gp && ev.injected==1);
    CHECK(ev.nmi_pending && !apic.nmi && !ev.nmi_blocked && ev.nmis==0 && ev.window);
    CHECK(ctl()==window && icpt()==(FIXED3|StockEvtVintrIntercept));
    CHECK(again());
    exit_with(0,0x1000,0); CHECK(!left() && !ev.submitted && !ev.queued && !inj());
    CHECK(stock_event_exit(&ev,vmcb,0x64,&stop) && !stop && !run() && inj()==nmi && !ev.nmi_pending);

    /* A vector requested between the two calls is not accepted next to the injected event. */
    cold(StockEvtCpuNrips); ev.queued=gp; CHECK(!run());
    request(0x51);
    CHECK(!run() && inj()==gp && requested(0x51) && !in_service(0x51) && !ev.armed && ev.window && ctl()==window);
    CHECK(again());

    /* The NMI that the second branch of rule 2 injected, and a second NMI latched meanwhile. */
    cold(StockEvtCpuNrips); stock_event_raise_nmi(&ev);
    CHECK(!run() && inj()==nmi && ev.submitted==nmi && ev.nmi_blocked);
    apic.nmi=1;
    CHECK(!run() && inj()==nmi && ev.submitted==nmi && ev.nmi_pending && ev.nmis==1 && !ev.window);
    CHECK(icpt()==(FIXED3|StockEvtIretIntercept) && again());

    /* With vNMI an NMI that arrives waits behind the injected event, as behind a queued one. */
    cold(StockEvtCpuNrips|StockEvtCpuVNmi); ev.queued=gp; CHECK(!run());
    apic.nmi=1;
    CHECK(!run() && inj()==gp && ev.submitted==gp && ev.nmi_pending && !(ctl()&StockEvtVNmi) && again());

    /* Every kind of queued event, alone, with a vector that waits in a window and with one that
     * only TPR masks: any number of calls delivers it exactly once. */
    static const uint64_t kinds[]={UINT64_C(0x80000051),UINT64_C(0x80000202),UINT64_C(0x80000306),
        UINT64_C(0x0000001880000b0d),UINT64_C(0x0000000280000b0e),UINT64_C(0x8000042e),UINT64_C(0x80000303)};
    for (unsigned n=0;n<sizeof(kinds)/sizeof(kinds[0]);++n) for (unsigned beside=0;beside<3;++beside) {
        cold(StockEvtCpuNrips);
        if (kinds[n]==UINT64_C(0x8000042e)) CHECK(stock_event_soft_interrupt(&ev,vmcb,0x2e,0x1002));
        else if (kinds[n]==UINT64_C(0x80000303)) {
            STOCK_EVT(uint64_t,StockEvtNextRip)=0x1001; CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,3,0));
        } else ev.queued=kinds[n];
        if (beside) request(0x51);
        if (beside==2) apic.tpr=0x50;
        CHECK(!run() && inj()==kinds[n] && ev.submitted==kinds[n] && !ev.queued);
        CHECK(beside!=1 || ev.window);
        CHECK(beside!=2 || (ev.deferred && ev.offered==0x51));
        CHECK(again() && ev.injected==1);
        exit_with(0,0x1000,0); CHECK(!left() && !ev.submitted && !ev.queued && !inj());
        CHECK(!run() && !inj() && ev.injected==1);
        /* Cut short instead: queued once more, and that entry can be given up as well. */
        cold(StockEvtCpuNrips); ev.queued=kinds[n]; ev.queued_soft=kinds[n]==UINT64_C(0x8000042e);
        CHECK(!run() && again());
        exit_with(kinds[n],0x1000,0); CHECK(!left() && !ev.submitted);
        CHECK(!run() && again());
    }

    /* An armed vector, an offer, a window, V_NMI and the window of an NMI in a shadow. */
    cold(StockEvtCpuNrips); request(0x51);
    CHECK(!run() && ev.armed && in_service(0x51) && again() && cpu_takes()==0x51 && !cpu_takes());
    exit_with(0,0x1000,0); CHECK(!left() && !run() && !(ctl()&StockEvtVIrq) && in_service(0x51));
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50;
    CHECK(!run() && ev.deferred && again() && ev.offers==1 && !in_service(0x51));
    guest_cr8(0); CHECK(cpu_takes()==0x51);
    exit_with(0,0x1000,0); CHECK(!left() && ev.taken==1 && in_service(0x51) && !requested(0x51));
    cold(StockEvtCpuNrips); request(0x51); STOCK_EVT(uint64_t,StockEvtRflags)=2;
    CHECK(!run() && ev.window && again() && ev.windows==1 && requested(0x51));
    cold(StockEvtCpuNrips|StockEvtCpuVNmi); apic.nmi=1; request(0x51);
    CHECK(!run() && (ctl()&StockEvtVNmi) && again() && ev.nmis==1 && !in_service(0x51));
    cold(StockEvtCpuNrips); stock_event_raise_nmi(&ev); STOCK_EVT(uint32_t,StockEvtShadow)=1;
    CHECK(!run() && ev.window && ev.nmi_pending && !inj() && again() && ev.windows==1);
    return 0;
}

/* The delays that the contract of stock_event_enter() names while a vector is
 * armed in V_IRQ: what waits gets no window, and is delivered at a later
 * entry. */
static int delays(void)
{
    const uint64_t gp=UINT64_C(0x0000001880000b0d), nmi=UINT64_C(0x80000202);

    /* A second vector behind the armed one. The guest has IF = 0, so an exit
     * finds the armed one not taken: still no window for the second. */
    cold(StockEvtCpuNrips); request(0x51);
    CHECK(!run() && ev.armed && in_service(0x51));
    STOCK_EVT(uint64_t,StockEvtRflags)=2; request(0x91);
    for (unsigned n=0;n<2;++n) {
        exit_with(0,0x1000,0); CHECK(!left());
        CHECK(!run() && ev.armed && !ev.window && (ctl()>>32)==0x51 && icpt()==FIXED3);
        CHECK(requested(0x91) && !in_service(0x91));
    }
    /* The armed one is taken; the entry after the next exit arms the second. */
    STOCK_EVT(uint64_t,StockEvtRflags)=0x202; CHECK(cpu_takes()==0x51);
    exit_with(0,0x1100,0); CHECK(!left() && !run() && ev.armed && (ctl()>>32)==0x91 && in_service(0x91));

    /* Without vNMI: an NMI that a shadow holds back while a vector is armed. */
    cold(StockEvtCpuNrips); request(0x51); CHECK(!run() && ev.armed);
    STOCK_EVT(uint32_t,StockEvtShadow)=1; exit_with(0,0x1000,0); CHECK(!left());
    stock_event_raise_nmi(&ev);
    CHECK(!run() && ev.armed && !ev.window && ev.nmi_pending && !inj() && icpt()==FIXED3 && (ctl()>>32)==0x51);
    STOCK_EVT(uint32_t,StockEvtShadow)=0; exit_with(0,0x1002,0); CHECK(!left());
    CHECK(!run() && inj()==nmi && !ev.nmi_pending && ev.armed);

    /* The same behind a queued event. */
    cold(StockEvtCpuNrips); request(0x51); CHECK(!run() && ev.armed);
    exit_with(0,0x1000,0); CHECK(!left());
    ev.queued=gp; stock_event_raise_nmi(&ev);
    CHECK(!run() && inj()==gp && ev.armed && !ev.window && ev.nmi_pending && icpt()==FIXED3 && (ctl()>>32)==0x51);
    exit_with(0,0x1002,0); CHECK(!left());
    CHECK(!run() && inj()==nmi && !ev.nmi_pending && ev.armed);
    return 0;
}

/* What a run loop that can make an exit asks beside the contract of
 * stock_event_enter(): does an NMI wait without an exit to come, and which
 * vector goes first when an armed one was not taken. */
static int forced(void)
{
    const uint64_t gp=UINT64_C(0x0000001880000b0d), nmi=UINT64_C(0x80000202);
    const char *stop;

    /* No vNMI. A second NMI waits for the IRET of the first one's handler: the
     * intercept brings the exit. Behind the intercepted IRET nothing does. */
    cold(StockEvtCpuNrips); CHECK(!run() && !stock_event_nmi_waits(&ev,vmcb));
    apic.nmi=1; CHECK(!run() && inj()==nmi && !stock_event_nmi_waits(&ev,vmcb));
    exit_with(0,0x2000,0); CHECK(!left()); apic.nmi=1;
    CHECK(!stock_event_nmi_due(&ev,vmcb,&apic)); /* its handler runs: a HLT there goes on */
    CHECK(!run() && ev.nmi_pending && (icpt()&StockEvtIretIntercept) && !stock_event_nmi_waits(&ev,vmcb));
    exit_with(0,0x2004,0); CHECK(!left() && stock_event_exit(&ev,vmcb,0x74,&stop) && !stop);
    CHECK(!run() && !inj() && icpt()==FIXED3 && stock_event_nmi_waits(&ev,vmcb));
    exit_with(0,0x1000,0); CHECK(!left() && stock_event_nmi_due(&ev,vmcb,&apic));
    CHECK(!run() && inj()==nmi && !stock_event_nmi_waits(&ev,vmcb));

    /* Behind an injected event, with vNMI too, and in a shadow. There is a
     * window without vNMI, and it needs RFLAGS.IF. */
    for (unsigned vnmi=0;vnmi<2;++vnmi) {
        cold(StockEvtCpuNrips|(vnmi?(uint32_t)StockEvtCpuVNmi:0u)); ev.queued=gp; apic.nmi=1;
        CHECK(!run() && inj()==gp && ev.window==!vnmi && stock_event_nmi_waits(&ev,vmcb));
        exit_with(0,0x3000,0); CHECK(!left() && !run() && !stock_event_nmi_waits(&ev,vmcb));
        CHECK(vnmi ? (ctl()&StockEvtVNmi)!=0 && !inj() : inj()==nmi);
        CHECK(stock_event_nmi_due(&ev,vmcb,&apic)==(int)vnmi); /* V_NMI not taken yet */
    }
    cold(StockEvtCpuNrips); STOCK_EVT(uint32_t,StockEvtShadow)=1; STOCK_EVT(uint64_t,StockEvtRflags)=2; apic.nmi=1;
    CHECK(!run() && !inj() && ev.window && stock_event_nmi_waits(&ev,vmcb));

    /* An armed vector that was not taken goes back, and the higher class is
     * armed; the first one is still requested and is not in service. */
    cold(StockEvtCpuNrips); request(0x51); CHECK(!run() && ev.armed && in_service(0x51));
    exit_with(0,0x1000,0); CHECK(!left() && !stock_event_hand_back(&ev,vmcb,&apic));
    CHECK(requested(0x51) && !in_service(0x51) && !(ctl()&StockEvtVIrq));
    request(0x91);
    CHECK(!run() && ev.armed && (ctl()>>32)==0x91 && in_service(0x91) && requested(0x51) && !in_service(0x51));
    /* One that was taken stays in service; a window and an offer are none. */
    CHECK(cpu_takes()==0x91);
    exit_with(0,0x1100,0); CHECK(!left() && !stock_event_hand_back(&ev,vmcb,&apic) && in_service(0x91) && !requested(0x91));
    cold(StockEvtCpuNrips); request(0x51); STOCK_EVT(uint64_t,StockEvtRflags)=2; CHECK(!run() && ev.window);
    exit_with(0,0x1000,0); CHECK(!left() && !stock_event_hand_back(&ev,vmcb,&apic) && ev.window && (ctl()&StockEvtVIrq));
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50; CHECK(!run() && ev.deferred);
    exit_with(0,0x1000,0); CHECK(!left() && !stock_event_hand_back(&ev,vmcb,&apic) && ev.deferred && requested(0x51));
    /* The VMCB names a vector that is not in service. */
    cold(StockEvtCpuNrips); request(0x51); CHECK(!run()); exit_with(0,0x1000,0); CHECK(!left());
    apic.isr[0x51>>5]=0; stop=stock_event_hand_back(&ev,vmcb,&apic);
    CHECK(stop && !strcmp(stop,"INTERRUPT REQUEUE"));
    return 0;
}

int main(void)
{
    uint64_t i=0x5a5a; const char *stop;
    /* Row 1: every legal event kind; reserved or impossible requests never produce an image. */
    CHECK(image(StockEvtIntr,0x51,0,0)==UINT64_C(0x80000051));
    CHECK(image(StockEvtNmi,0x99,0,0)==UINT64_C(0x80000202));
    CHECK(image(StockEvtException,6,0,0)==UINT64_C(0x80000306));
    CHECK(image(StockEvtException,13,1,0x18)==UINT64_C(0x0000001880000b0d));
    CHECK(image(StockEvtException,14,1,2)==UINT64_C(0x0000000280000b0e));
    CHECK(image(StockEvtSoft,0x2e,0,0)==UINT64_C(0x8000042e));
    for (unsigned type=0;type<16;++type) {
        int ok=stock_event_encode(type,0x41,0,0,&i);
        CHECK(ok==(type==StockEvtIntr || type==StockEvtNmi || type==StockEvtSoft));
    }
    i=0x5a5a;
    CHECK(!stock_event_encode(1,0x41,0,0,&i) && !stock_event_encode(5,3,0,0,&i) && i==0x5a5a);
    CHECK(!stock_event_encode(StockEvtException,2,0,0,&i) && !stock_event_encode(StockEvtException,32,0,0,&i));
    CHECK(!stock_event_encode(StockEvtException,13,0,0,&i) && !stock_event_encode(StockEvtException,6,1,0,&i));
    CHECK(!stock_event_encode(StockEvtIntr,0x41,1,0,&i) && !stock_event_encode(StockEvtIntr,256,0,0,&i) && i==0x5a5a);
    CHECK(!stock_event_image_legal(0x00000306) && !stock_event_image_legal(UINT64_C(0x80000141)) &&
          !stock_event_image_legal(UINT64_C(0x80000541)) && !stock_event_image_legal(UINT64_C(0x80000302)) &&
          !stock_event_image_legal(UINT64_C(0x80001306)) && !stock_event_image_legal(UINT64_C(0x80000851)) &&
          stock_event_image_legal(UINT64_C(0x80000b0e)));
    /* A reserved type that reaches the queue is refused and EVENTINJ stays clear. */
    cold(StockEvtCpuNrips); ev.queued=UINT64_C(0x80000541);
    CHECK((stop=run())!=0 && !strcmp(stop,"EVENTINJ RESERVED") && !inj() && !ev.queued);

    /* Row 2: EXITINTINFO.V = 1 -> the same type, vector and error code on the next entry. */
    cold(StockEvtCpuNrips);
    CHECK(!run() && !inj() && ctl()==StockEvtVIntrMasking && gate());
    exit_with(UINT64_C(0x0000001880000b0d),0x1000,0);           /* native #GP(18h), e.g. NPF on the stack */
    CHECK(!left() && !run() && inj()==UINT64_C(0x0000001880000b0d) && ev.reinjected==1);
    exit_with(0,0x2000,0); CHECK(!left() && !inj() && !run() && !inj()); /* delivered once only */
    exit_with(UINT64_C(0xdeadbeef80000306),0x2000,0);           /* no EV: stale error bits are not carried */
    CHECK(!left() && !run() && inj()==UINT64_C(0x80000306));
    exit_with(UINT64_C(0x80000051),0x2000,0);                   /* external or virtual interrupt 51h */
    CHECK(!left() && !run() && inj()==UINT64_C(0x80000051));
    exit_with(UINT64_C(0x80000202),0x2000,0);                   /* NMI */
    CHECK(!left() && !run() && inj()==UINT64_C(0x80000202) && ev.nmi_blocked);
    exit_with(UINT64_C(0x8000042e),0x2000,0);                   /* native INT 2Eh: re-executes, never re-injected */
    CHECK(!left() && !run() && !inj() && ev.reexecuted==1);
    exit_with(UINT64_C(0x80000303),0x2000,0);                   /* native INT3 likewise */
    CHECK(!left() && !run() && !inj() && ev.reexecuted==2);
    exit_with(UINT64_C(0x80000541),0x2000,0);                   /* reserved type from the VMCB stops */
    CHECK((stop=left())!=0 && !strcmp(stop,"EXITINTINFO RESERVED") && !ev.queued);

    /* Our own injected #GP, interrupted: resubmitted bit for bit. (The
     * stock policy does not intercept #PF, #BP or #OF, so the scenarios
     * below use #GP as the intercepted exception. The #BP ones are for a
     * caller that intercepts #BP and #OF, which the layer reflects.) */
    cold(StockEvtCpuNrips);
    exit_with(0,0x3000,0); CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,13,6));
    CHECK(!run() && inj()==UINT64_C(0x0000000680000b0d));
    exit_with(UINT64_C(0x0000000680000b0d),0x3000,0);
    CHECK(!left() && !inj() && !run() && inj()==UINT64_C(0x0000000680000b0d) && ev.reinjected==1);
    /* A #PF the processor delivered itself, interrupted by a nested page
     * fault: EXITINTINFO carries its error code, and both are injected
     * again. CR2 is not this layer's: the processor wrote it before the
     * delivery began (APM vol. 2 §8.2.15, §15.12.15). */
    cold(StockEvtCpuNrips); CHECK(!run());
    exit_with(UINT64_C(0x0000000280000b0e),0x3100,0);
    CHECK(!left() && ev.queued==UINT64_C(0x0000000280000b0e) && ev.reinjected==1 && !stock_event_int1_due(&ev));
    CHECK(!run() && inj()==UINT64_C(0x0000000280000b0e) && STOCK_EVT(uint64_t,StockEvtRip)==0x3100);
    /* #BP: return RIP from nRIP; an interrupted delivery restores nRIP (zero after an NPF). */
    cold(StockEvtCpuNrips);
    exit_with(0,0x4000,0); STOCK_EVT(uint64_t,StockEvtNextRip)=0x4001; CHECK(!left());
    CHECK(!stock_event_exception(&ev,vmcb,&apic,3,0) && STOCK_EVT(uint64_t,StockEvtRip)==0x4001);
    CHECK(!run() && inj()==UINT64_C(0x80000303) && STOCK_EVT(uint64_t,StockEvtNextRip)==0x4001);
    exit_with(UINT64_C(0x80000303),0x4001,0); STOCK_EVT(uint64_t,StockEvtNextRip)=0; CHECK(!left());
    CHECK(!run() && inj()==UINT64_C(0x80000303) && STOCK_EVT(uint64_t,StockEvtNextRip)==0x4001);
    /* The same image at another RIP is a native INT3, not ours: it re-executes. */
    exit_with(UINT64_C(0x80000303),0x4abc,0); CHECK(!left() && !ev.queued && ev.reexecuted==1);
    CHECK(stock_event_exception(&ev,vmcb,&apic,3,0)!=0);         /* nRIP 4001h does not follow RIP 4ABCh */
    exit_with(0,0x4000,0); STOCK_EVT(uint64_t,StockEvtNextRip)=0x4001; CHECK(!left());
    CHECK(!stock_event_exception(&ev,vmcb,&apic,3,0) && !run() && inj()==UINT64_C(0x80000303));
    /* ... and an exception intercepted during that delivery sees the INT3 address again. */
    exit_with(UINT64_C(0x80000303),0x4001,0); CHECK(!left());
    CHECK(!stock_event_exception(&ev,vmcb,&apic,13,2) && STOCK_EVT(uint64_t,StockEvtRip)==0x4000);
    CHECK(!run() && inj()==UINT64_C(0x0000000280000b0d));
    /* #BP without a usable nRIP and without an advanced RIP is refused, not guessed. */
    cold(StockEvtCpuNrips); exit_with(0,0x4000,0); CHECK(!left());
    CHECK((stop=stock_event_exception(&ev,vmcb,&apic,3,0))!=0 && !strcmp(stop,"SOFT EXCEPTION WITHOUT NRIP") && !ev.queued);
    CHECK((stop=stock_event_exception(&ev,vmcb,&apic,2,0))!=0 && (stop=stock_event_exception(&ev,vmcb,&apic,32,0))!=0);
    /* Software interrupt needs NRIPS and a plausible return address. */
    cold(0); CHECK(!stock_event_soft_interrupt(&ev,vmcb,0x2e,0x1002));
    cold(StockEvtCpuNrips);
    CHECK(!stock_event_soft_interrupt(&ev,vmcb,0x2e,0x1000) && !stock_event_soft_interrupt(&ev,vmcb,0x2e,0x1010));
    CHECK(stock_event_soft_interrupt(&ev,vmcb,0x2e,0x1002) && !stock_event_soft_interrupt(&ev,vmcb,0x2e,0x1002));
    CHECK(!run() && inj()==UINT64_C(0x8000042e) && STOCK_EVT(uint64_t,StockEvtNextRip)==0x1002);
    /* Our INT 2Eh interrupted: resubmitted with its nRIP; superseded by a fault: RIP stays at the INTn. */
    exit_with(UINT64_C(0x8000042e),0x1000,0); STOCK_EVT(uint64_t,StockEvtNextRip)=0; CHECK(!left());
    CHECK(!run() && inj()==UINT64_C(0x8000042e) && STOCK_EVT(uint64_t,StockEvtNextRip)==0x1002 && ev.reexecuted==0);
    exit_with(UINT64_C(0x8000042e),0x1000,0); CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,13,0x172));
    CHECK(STOCK_EVT(uint64_t,StockEvtRip)==0x1000 && !run() && inj()==UINT64_C(0x0000017280000b0d));
    /* INTO (vector 4) takes its return RIP from nRIP as well. */
    cold(StockEvtCpuNrips); exit_with(0,0x4100,0); STOCK_EVT(uint64_t,StockEvtNextRip)=0x4101; CHECK(!left());
    CHECK(!stock_event_exception(&ev,vmcb,&apic,4,0) && !run() && inj()==UINT64_C(0x80000304));
    CHECK(STOCK_EVT(uint64_t,StockEvtRip)==0x4101 && STOCK_EVT(uint64_t,StockEvtNextRip)==0x4101);
    /* nRIP zero but the caller advanced RIP past the INT3: that RIP is the return address. */
    cold(StockEvtCpuNrips); exit_with(0,0x4200,0); CHECK(!left()); STOCK_EVT(uint64_t,StockEvtRip)=0x4201;
    CHECK(!stock_event_exception(&ev,vmcb,&apic,3,0) && !run() && STOCK_EVT(uint64_t,StockEvtNextRip)==0x4201);
    exit_with(UINT64_C(0x80000303),0x4201,0); CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,13,0));
    CHECK(STOCK_EVT(uint64_t,StockEvtRip)==0x4200);

    /* Row 3: a request that only TPR masks is offered to the processor, not accepted, and not
     * taken while it is masked: neither at entry nor after CR8 writes that keep it masked. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50;
    CHECK(!run() && ctl()==((UINT64_C(0x51)<<32)|StockEvtVIntrMasking|StockEvtVIrq|(5u<<16)|5u) && !inj());
    CHECK(ev.deferred && ev.offered==0x51 && !ev.armed && ev.offers==1 && icpt()==FIXED3 && cr()==FIXED0);
    CHECK(requested(0x51) && !in_service(0x51) && stock_apic_ppr(&apic)==0x50); /* an offer is not an acceptance */
    CHECK(!cpu_takes());
    exit_with(0,0x1000,0);                                       /* any exit while it is still offered */
    CHECK(!left() && !ev.took && requested(0x51) && !in_service(0x51));
    CHECK(!run() && ev.deferred && ev.offers==1 && (ctl()>>32)==0x51 && !cpu_takes()); /* the same offer */
    guest_cr8(9); CHECK(!cpu_takes());
    guest_cr8(5); CHECK(!cpu_takes());                           /* class 5 is not above TPR class 5 */
    /* The guest lowers CR8 below the class: the processor takes the vector there, once, and no
     * entry of this sequence intercepted CR8 (run() checks that on every entry). The model
     * catches up at the next exit, whatever the guest did to CR8 in its handler. */
    guest_cr8(4); CHECK(cpu_takes()==0x51 && !cpu_takes());
    guest_cr8(0xd);
    exit_with(0,0x1100,0);                                       /* e.g. the handler's EOI store */
    CHECK(!left() && ev.took==0x51 && ev.taken==1 && in_service(0x51) && !requested(0x51));
    CHECK(apic.tpr==0xd0 && stock_apic_ppr(&apic)==0xd0);
    CHECK(!run() && ctl()==(StockEvtVIntrMasking|0xdu) && !ev.deferred && !ev.armed);
    exit_with(0,0x1200,0); CHECK(!left() && !ev.took && ev.taken==1 && in_service(0x51) && !run());
    /* Lowered with IF = 0 and an exit before IF is set: only IF holds it now, so the window. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50; STOCK_EVT(uint64_t,StockEvtRflags)=2;
    CHECK(!run() && ev.deferred && !ev.window);
    guest_cr8(0); CHECK(!cpu_takes());
    exit_with(0,0x1000,0); CHECK(!left() && apic.tpr==0 && !ev.took && !in_service(0x51));
    CHECK(!run() && ev.window && !ev.deferred && !in_service(0x51) && icpt()==(FIXED3|StockEvtVintrIntercept));
    STOCK_EVT(uint64_t,StockEvtRflags)=0x202; exit_with(0,0x1002,0);
    CHECK(!left() && stock_event_exit(&ev,vmcb,0x64,&stop) && !stop);
    CHECK(!run() && ev.armed && in_service(0x51) && cpu_takes()==0x51);
    /* A request above TPR that arrives meanwhile is accepted; the offer is made again later. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50; CHECK(!run() && ev.offered==0x51);
    exit_with(0,0x1000,0); CHECK(!left()); request(0x91);
    CHECK(!run() && ev.armed && !ev.deferred && (ctl()>>32)==0x91 && in_service(0x91) && requested(0x51));
    CHECK(cpu_takes()==0x91);
    exit_with(0,0x1100,0); CHECK(!left() && !ev.took && !in_service(0x51));
    CHECK(!run() && !(ctl()&StockEvtVIrq) && !ev.deferred);     /* class 5 is below the in-service class 9 */
    apic.isr[4]=0;                                               /* EOI of 91h */
    CHECK(!run() && ev.deferred && ev.offered==0x51 && ev.offers==2 && !cpu_takes());
    /* Only a class above every in-service class is offered. */
    cold(StockEvtCpuNrips); apic.isr[3]=1u<<1; apic.tpr=0x70; request(0x51); request(0x6f);
    CHECK(!run() && !(ctl()&StockEvtVIrq) && !ev.deferred && stock_apic_ppr(&apic)==0x70);
    request(0x71);
    CHECK(!run() && ev.deferred && ev.offered==0x71 && ((ctl()>>16)&0xf)==7 && (ctl()&0xf)==7 && !cpu_takes());
    apic.svr=0xff; CHECK(!run() && !(ctl()&StockEvtVIrq) && !ev.deferred); /* software-disabled APIC offers nothing */
    /* The offer may accompany EVENTINJ and a due V_NMI: nothing is accepted in such an entry. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50; CHECK(!run()); exit_with(0,0x1000,0);
    CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,13,0));
    CHECK(!run() && inj()==UINT64_C(0x80000b0d) && ev.deferred && (ctl()>>32)==0x51 && icpt()==FIXED3 && !in_service(0x51));
    CHECK(ev.offers==1 && !cpu_takes());
    cold(StockEvtCpuNrips|StockEvtCpuVNmi); apic.nmi=1; request(0x51); apic.tpr=0x50;
    CHECK(!run() && (ctl()&StockEvtVNmi) && ev.deferred && (ctl()>>32)==0x51 && icpt()==FIXED3 && !in_service(0x51));
    /* A taken offer whose delivery was interrupted is in service and re-injected like any other;
     * an exception intercepted during the re-injection puts it back in IRR. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50; CHECK(!run());
    guest_cr8(0); CHECK(cpu_takes()==0x51);
    exit_with(UINT64_C(0x80000051),0x6000,0);                   /* e.g. NPF on the first push */
    CHECK(!left() && ev.took==0x51 && in_service(0x51) && !requested(0x51) && ev.queued==UINT64_C(0x80000051));
    CHECK(!run() && inj()==UINT64_C(0x80000051) && !(ctl()&StockEvtVIrq));
    exit_with(UINT64_C(0x80000051),0x6000,0); CHECK(!left() && !ev.took && !stock_event_exception(&ev,vmcb,&apic,14,2));
    CHECK(requested(0x51) && !in_service(0x51) && ev.taken==1 && ev.requeued==1);
    /* EXITINTINFO shows the offered vector being delivered while V_IRQ is still set: §15.21.4
     * clears V_IRQ before the IDT is accessed, so the offer cannot be told from a second request.
     * Stop; nothing is accepted or queued. Another vector's type 0 image is not this case. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50; CHECK(!run());
    exit_with(UINT64_C(0x80000051),0x6000,0);
    CHECK((stop=left())!=0 && !strcmp(stop,"VIRTUAL INTERRUPT DELIVERED WITH V_IRQ SET"));
    CHECK(!ev.took && !ev.taken && !ev.queued && requested(0x51) && !in_service(0x51));
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50; CHECK(!run());
    exit_with(UINT64_C(0x80000031),0x6000,0);
    CHECK(!left() && ev.queued==UINT64_C(0x80000031) && ev.deferred && !ev.took && requested(0x51));
    /* Interrupt shadow, as on the entry after a lazy page owner restarted the instruction behind
     * an STI (stock_lazy_long_profile: shadow set, IF = 1, EXITINTINFO not valid). A request that
     * TPR masks is offered there too. An offer accepts nothing, so nothing is armed inside the
     * shadow: IRR keeps the vector and PPR is the task priority. The processor holds a virtual
     * interrupt back for the shadow as it does for V_TPR (§15.21.4).
     * Not early: the shadowed instruction is the MOV that lowers CR8. Nothing is taken inside the
     * shadow; at the boundary after it the vector is taken, once. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50; STOCK_EVT(uint32_t,StockEvtShadow)=1;
    CHECK(!run() && ev.deferred && ev.offered==0x51 && !ev.armed && !ev.window && icpt()==FIXED3 && !inj());
    CHECK(requested(0x51) && !in_service(0x51) && stock_apic_ppr(&apic)==0x50);
    guest_cr8(0); CHECK(!cpu_takes());
    STOCK_EVT(uint32_t,StockEvtShadow)=0; CHECK(cpu_takes()==0x51 && !cpu_takes());
    exit_with(0,0x1100,0);
    CHECK(!left() && ev.took==0x51 && ev.taken==1 && in_service(0x51) && !requested(0x51));
    /* An offer that is outstanding when such a restart exits is made again on the shadowed entry:
     * the same offer, still not accepted, still not taken. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50; CHECK(!run() && ev.offers==1);
    STOCK_EVT(uint32_t,StockEvtShadow)=1; exit_with(0,0x1400,0); CHECK(!left() && !ev.took);
    CHECK(!run() && ev.deferred && ev.offers==1 && !ev.armed && !ev.window && !in_service(0x51) && !cpu_takes());
    /* Not lost, and never in service before it is delivered: the shadowed instruction is a CLI
     * and CR8 drops with IF = 0. The next entry requests the window; a second STI whose next
     * instruction faults in its shadow keeps the window and arms nothing; the vector is armed
     * only at the entry after the VINTR exit, outside the shadow. */
    STOCK_EVT(uint32_t,StockEvtShadow)=0; STOCK_EVT(uint64_t,StockEvtRflags)=2;
    guest_cr8(0); CHECK(!cpu_takes());
    exit_with(0,0x1500,0); CHECK(!left() && !ev.took && apic.tpr==0 && !in_service(0x51));
    CHECK(!run() && ev.window && !ev.armed && !ev.deferred && !in_service(0x51));
    STOCK_EVT(uint64_t,StockEvtRflags)=0x202; STOCK_EVT(uint32_t,StockEvtShadow)=1;
    exit_with(0,0x1600,0); CHECK(!left());
    CHECK(!run() && ev.window && !ev.armed && !in_service(0x51) && icpt()==(FIXED3|StockEvtVintrIntercept) && !cpu_takes());
    STOCK_EVT(uint32_t,StockEvtShadow)=0; exit_with(0,0x1602,0);
    CHECK(!left() && stock_event_exit(&ev,vmcb,0x64,&stop) && !stop);
    CHECK(!run() && ev.armed && in_service(0x51) && cpu_takes()==0x51 && ev.taken==0);
    /* A taken offer is accepted at the exit that reports it even when that exit carries a shadow
     * (the handler's STI, then a lazy fetch fault): it has been delivered. Once, and not offered
     * again on the shadowed entry or after it. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50; CHECK(!run() && ev.deferred);
    guest_cr8(0); CHECK(cpu_takes()==0x51);
    STOCK_EVT(uint32_t,StockEvtShadow)=1; exit_with(0,0x1700,0);
    CHECK(!left() && ev.took==0x51 && ev.taken==1 && in_service(0x51) && !requested(0x51));
    CHECK(!run() && !ev.deferred && !ev.armed && !ev.window && !(ctl()&StockEvtVIrq) && !inj());
    STOCK_EVT(uint32_t,StockEvtShadow)=0; CHECK(!cpu_takes());
    exit_with(0,0x1702,0); CHECK(!left() && !ev.took && ev.taken==1 && !run() && !(ctl()&StockEvtVIrq));
    /* The offer shares a shadowed entry with EVENTINJ (an intercepted #GP inside the shadow) and
     * with a pending vNMI. Neither accepts it; it is taken once when CR8 drops. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50; CHECK(!run() && ev.offers==1);
    STOCK_EVT(uint32_t,StockEvtShadow)=1; exit_with(0,0x1800,0);
    CHECK(!left() && !ev.took && !stock_event_exception(&ev,vmcb,&apic,13,0));
    CHECK(!run() && inj()==UINT64_C(0x80000b0d) && ev.deferred && ev.offers==1 && (ctl()>>32)==0x51 && icpt()==FIXED3);
    CHECK(!ev.armed && !ev.window && !in_service(0x51) && requested(0x51) && !cpu_takes());
    STOCK_EVT(uint32_t,StockEvtShadow)=0; CHECK(!cpu_takes());
    guest_cr8(0); CHECK(cpu_takes()==0x51 && !cpu_takes());
    exit_with(0,0x1900,0); CHECK(!left() && ev.took==0x51 && ev.taken==1 && in_service(0x51) && !ev.queued);
    cold(StockEvtCpuNrips|StockEvtCpuVNmi); request(0x51); apic.tpr=0x50; STOCK_EVT(uint32_t,StockEvtShadow)=1;
    stock_event_raise_nmi(&ev);
    CHECK(!run() && !inj() && (ctl()&StockEvtVNmi) && ev.deferred && (ctl()>>32)==0x51 && !ev.window);
    CHECK(!in_service(0x51) && requested(0x51) && !cpu_takes());
    /* The processor reports a vector taken that this xAPIC does not request: stop, accept nothing. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50; CHECK(!run());
    guest_cr8(0); CHECK(cpu_takes()==0x51); apic.irr[2]=0;
    exit_with(0,0x1000,0);
    CHECK((stop=left())!=0 && !strcmp(stop,"VIRTUAL INTERRUPT NOT REQUESTED") && !in_service(0x51) && !ev.taken);

    /* Row 3 / negative: a request above TPR is accepted at entry; one in service is not overtaken. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x40;
    CHECK(!run() && ctl()==((UINT64_C(0x51)<<32)|StockEvtVIntrMasking|StockEvtVIrq|(5u<<16)|4u));
    CHECK(in_service(0x51) && !requested(0x51) && !inj() && icpt()==FIXED3 && gate());
    CHECK(ev.armed && !ev.deferred);
    exit_with(0,0x1000,0);                                       /* e.g. physical INTR first: not taken yet */
    request(0x5f); request(0x42);
    CHECK(!left() && !run() && (ctl()>>32)==0x51 && requested(0x5f) && requested(0x42) && gate());
    exit_with(0,0x1100,1);                                       /* taken */
    CHECK(!left() && !run() && ctl()==(StockEvtVIntrMasking|4u) && requested(0x5f) && !in_service(0x5f));
    CHECK(!ev.armed && !ev.deferred);                            /* 5Fh is held by ISR, not by TPR: no offer */
    apic.svr=0xff; request(0xe1); CHECK(!run() && !(ctl()&StockEvtVIrq));
    apic.svr=0x1ff; apic.irr[7]=0;                               /* software-disabled APIC delivers nothing */
    request(0x61);                                               /* a higher class may nest */
    CHECK(!run() && (ctl()>>32)==0x61 && in_service(0x61) && in_service(0x51));
    exit_with(0,0x1200,1); CHECK(!left());
    apic.isr[3]=0;                                               /* EOI of 61h */
    CHECK(!run() && !(ctl()&StockEvtVIrq) && requested(0x5f));  /* 51h still in service */
    apic.isr[2]=0;                                               /* EOI of 51h */
    CHECK(!run() && (ctl()>>32)==0x5f && in_service(0x5f));
    exit_with(0,0x1300,1); CHECK(!left()); apic.isr[2]=0;
    CHECK(!run() && ev.deferred && (ctl()>>32)==0x42 && requested(0x42) && !in_service(0x42)); /* class 4 is not above TPR class 4: offered */
    CHECK(!cpu_takes());
    apic.tpr=0x30;                                               /* e.g. a store to the xAPIC TPR */
    CHECK(!run() && (ctl()>>32)==0x42 && ((ctl()>>16)&0xf)==4 && (ctl()&0xf)==3 && ev.armed && !ev.deferred && in_service(0x42));
    /* V_TPR follows the APIC TPR. With a nonzero sub-class the entry intercepts CR8 writes (the
     * write has to clear it, §16.6.4) and V_TPR is not read back; without one CR8 writes are not
     * intercepted and a changed V_TPR is the guest's CR8 write. */
    cold(StockEvtCpuNrips); apic.tpr=0xa3;
    CHECK(!run() && (ctl()&0xff)==0xa && ev.cr8_trap && cr()==(FIXED0|StockEvtCr8WriteIntercept));
    guest_cr8(0xc); exit_with(0,0x1000,0); CHECK(!left() && apic.tpr==0xa3);
    apic.tpr=0xc0;                                               /* the intercepted write as stock_exit_cr emulates it */
    CHECK(!run() && (ctl()&0xff)==0xc && !ev.cr8_trap && cr()==FIXED0);
    guest_cr8(2); exit_with(0,0x1000,0); CHECK(!left() && apic.tpr==0x20 && !run() && (ctl()&0xff)==2);
    /* A store to the xAPIC TPR and CR8 agree in both directions; PPR follows either. */
    { uint32_t value=0x70;
      CHECK(stock_apic_mmio(&apic,0,STOCK_APIC_BASE+0x80,4,0,&value));
      CHECK(!run() && (ctl()&0xf)==7 && cr()==FIXED0);           /* MOV from CR8 returns V_TPR (§15.21.2) */
      guest_cr8(3); exit_with(0,0x1000,0); CHECK(!left());
      value=0; CHECK(stock_apic_mmio(&apic,0,STOCK_APIC_BASE+0x80,4,1,&value) && value==0x30);
      value=0; CHECK(stock_apic_mmio(&apic,0,STOCK_APIC_BASE+0xa0,4,1,&value) && value==0x30);
      value=0x7b; CHECK(stock_apic_mmio(&apic,0,STOCK_APIC_BASE+0x80,4,0,&value));
      CHECK(!run() && (ctl()&0xf)==7 && cr()==(FIXED0|StockEvtCr8WriteIntercept)); /* the class; the sub-class needs the intercept */
      value=0; CHECK(stock_apic_mmio(&apic,0,STOCK_APIC_BASE+0xa0,4,1,&value) && value==0x7b); }

    /* Row 4: nothing is injected inside an interrupt shadow; the window is requested instead. */
    cold(StockEvtCpuNrips); request(0x51); stock_event_raise_nmi(&ev);
    STOCK_EVT(uint32_t,StockEvtShadow)=1;
    CHECK(!run() && !inj() && requested(0x51) && !in_service(0x51) && ev.nmi_pending);
    CHECK(ctl()==(StockEvtVIntrMasking|StockEvtVIrq|StockEvtVIgnTpr|StockEvtVPrio) && gate());
    CHECK(icpt()==(FIXED3|StockEvtVintrIntercept) && ev.window && ev.windows==1);
    exit_with(0,0x1001,0); STOCK_EVT(uint32_t,StockEvtShadow)=0;
    CHECK(!left() && stock_event_exit(&ev,vmcb,0x64,&stop) && !stop && !ev.window);
    CHECK(!run() && inj()==UINT64_C(0x80000202) && requested(0x51) && !in_service(0x51));     /* NMI first */
    CHECK((ctl()&StockEvtVIgnTpr) && !(ctl()>>32) && icpt()==(FIXED3|StockEvtVintrIntercept|StockEvtIretIntercept));
    /* IF = 0: same window, no acceptance; the interrupt is delivered after 64h. */
    cold(StockEvtCpuNrips); request(0x51); STOCK_EVT(uint64_t,StockEvtRflags)=2;
    CHECK(!run() && !inj() && requested(0x51) && icpt()==(FIXED3|StockEvtVintrIntercept) && gate());
    CHECK(!run() && ev.windows==1);                              /* still one request */
    STOCK_EVT(uint64_t,StockEvtRflags)=0x202; exit_with(0,0x1002,0);
    CHECK(!left() && stock_event_exit(&ev,vmcb,0x64,&stop) && !stop);
    CHECK(!run() && (ctl()>>32)==0x51 && !(ctl()&StockEvtVIgnTpr) && icpt()==FIXED3 && in_service(0x51) && gate());
    /* The window gives way to the offer when TPR comes to mask the request, and 64h without a
     * window stops. */
    cold(StockEvtCpuNrips); request(0x51); STOCK_EVT(uint64_t,StockEvtRflags)=2;
    CHECK(!run() && ev.window); apic.tpr=0x60;
    CHECK(!run() && !ev.window && ev.deferred && icpt()==FIXED3);
    CHECK(ctl()==((UINT64_C(0x51)<<32)|StockEvtVIntrMasking|StockEvtVIrq|(5u<<16)|6u));
    CHECK(stock_event_exit(&ev,vmcb,0x64,&stop) && stop && !strcmp(stop,"UNREQUESTED VINTR"));
    CHECK(stock_event_exit(&ev,vmcb,0x74,&stop) && stop && !strcmp(stop,"UNREQUESTED IRET"));
    CHECK(!stock_event_exit(&ev,vmcb,0x78,&stop) && !stop);
    /* A vector is never accepted in an entry that injects an event: the window accompanies
     * EVENTINJ, and the vector is delivered after 64h. Bounded: no repeated 64h. */
    cold(StockEvtCpuNrips); request(0x51); exit_with(0,0x1000,0);
    CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,13,0));
    CHECK(!run() && inj()==UINT64_C(0x80000b0d) && requested(0x51) && !in_service(0x51));
    CHECK(ctl()==(StockEvtVIntrMasking|StockEvtVIrq|StockEvtVIgnTpr|StockEvtVPrio) && icpt()==(FIXED3|StockEvtVintrIntercept));
    exit_with(0,0x1800,0); CHECK(!left() && stock_event_exit(&ev,vmcb,0x64,&stop) && !stop);
    CHECK(!run() && !inj() && (ctl()>>32)==0x51 && in_service(0x51) && icpt()==FIXED3 && ev.windows==1);
    exit_with(0,0x1900,1); CHECK(!left() && !run() && ctl()==StockEvtVIntrMasking && icpt()==FIXED3 && ev.windows==1);
    /* An armed vector the guest has not taken stays armed next to a later injection. */
    cold(StockEvtCpuNrips); request(0x51); CHECK(!run() && ev.armed);
    exit_with(0,0x1000,0); CHECK(!left()); ev.queued=UINT64_C(0x80000306);
    CHECK(!run() && inj()==UINT64_C(0x80000306) && (ctl()>>32)==0x51 && !(ctl()&StockEvtVIgnTpr) && icpt()==FIXED3);
    /* An NMI held back by an injected event gets the window and is injected right after it. */
    cold(StockEvtCpuNrips); exit_with(0,0x1000,0); CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,6,0));
    stock_event_raise_nmi(&ev);
    CHECK(!run() && inj()==UINT64_C(0x80000306) && ev.nmi_pending && icpt()==(FIXED3|StockEvtVintrIntercept));
    exit_with(0,0x1a00,0); CHECK(!left() && stock_event_exit(&ev,vmcb,0x64,&stop) && !stop);
    CHECK(!run() && inj()==UINT64_C(0x80000202) && icpt()==(FIXED3|StockEvtIretIntercept) && !ev.window);

    /* Row 4: an NMI is not injected while NMI-blocked; IRET intercept and RIP progress end the blocking. */
    cold(StockEvtCpuNrips); apic.nmi=1;
    CHECK(!run() && inj()==UINT64_C(0x80000202) && !apic.nmi && ev.nmi_blocked && icpt()==(FIXED3|StockEvtIretIntercept));
    exit_with(0,0x5000,0); CHECK(!left()); apic.nmi=1;
    CHECK(!run() && !inj() && ev.nmi_pending && icpt()==(FIXED3|StockEvtIretIntercept) && gate());
    exit_with(0,0x5040,0); CHECK(!left() && stock_event_exit(&ev,vmcb,0x74,&stop) && !stop);
    CHECK(!run() && !inj() && icpt()==FIXED3 && ev.nmi_blocked);      /* IRET not retired yet */
    exit_with(0,0x5040,0); CHECK(!left() && !run() && !inj() && ev.nmi_blocked); /* e.g. NPF inside IRET */
    exit_with(0,0x1234,0); CHECK(!left() && !ev.nmi_blocked);
    CHECK(!run() && inj()==UINT64_C(0x80000202) && ev.nmis==2);
    /* vNMI only when CPUID reports it: V_NMI is set, hardware owns the mask, no IRET intercept. */
    cold(StockEvtCpuNrips|StockEvtCpuVNmi); apic.nmi=1; STOCK_EVT(uint32_t,StockEvtShadow)=1;
    CHECK(!run() && !inj() && (ctl()&(StockEvtVNmiEnable|StockEvtVNmi))==(StockEvtVNmiEnable|StockEvtVNmi));
    CHECK(icpt()==FIXED3 && gate());
    STOCK_EVT(uint32_t,StockEvtIntCtl)=(STOCK_EVT(uint32_t,StockEvtIntCtl)&~(uint32_t)StockEvtVNmi)|StockEvtVNmiMask;
    exit_with(0,0x5000,0); CHECK(!left() && ev.nmi_blocked && !run() && (ctl()&StockEvtVNmiMask) && icpt()==FIXED3);
    STOCK_EVT(uint32_t,StockEvtIntCtl)&=~(uint32_t)StockEvtVNmiMask;
    exit_with(0,0x5100,0); CHECK(!left() && !ev.nmi_blocked);
    /* vNMI due and a fixed vector pending: the vector is not accepted in that entry (the CPU
     * takes the NMI first); it is accepted once the NMI is taken and masked. */
    cold(StockEvtCpuNrips|StockEvtCpuVNmi); apic.nmi=1; request(0x51);
    CHECK(!run() && !in_service(0x51) && requested(0x51) && (ctl()&StockEvtVNmi) && (ctl()&StockEvtVIgnTpr));
    CHECK(icpt()==(FIXED3|StockEvtVintrIntercept) && !ev.armed);
    STOCK_EVT(uint32_t,StockEvtIntCtl)=(STOCK_EVT(uint32_t,StockEvtIntCtl)&~(uint32_t)StockEvtVNmi)|StockEvtVNmiMask;
    exit_with(0,0x5200,0); CHECK(!left() && stock_event_exit(&ev,vmcb,0x64,&stop) && !stop);
    CHECK(!run() && in_service(0x51) && (ctl()>>32)==0x51 && (ctl()&StockEvtVNmiMask) && icpt()==FIXED3);
    /* vNMI delivery interrupted: EXITINTINFO type 2 goes back through EVENTINJ, no IRET intercept. */
    cold(StockEvtCpuNrips|StockEvtCpuVNmi); apic.nmi=1; CHECK(!run() && (ctl()&StockEvtVNmi));
    STOCK_EVT(uint32_t,StockEvtIntCtl)&=~(uint32_t)StockEvtVNmi;
    exit_with(UINT64_C(0x80000202),0x5300,0);
    CHECK(!left() && !run() && inj()==UINT64_C(0x80000202) && icpt()==FIXED3 && (ctl()&StockEvtVNmiEnable));

    /* Negative: an exception intercepted during delivery of another event does not lose the first. */
    cold(StockEvtCpuNrips); request(0x51);
    CHECK(!run() && in_service(0x51));
    exit_with(UINT64_C(0x80000051),0x6000,1);                   /* #GP while delivering interrupt 51h */
    CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,13,2));
    CHECK(requested(0x51) && !in_service(0x51) && ev.requeued==1);
    CHECK(!run() && inj()==UINT64_C(0x0000000280000b0d) && (ctl()&StockEvtVIgnTpr) && !(ctl()>>32) && !in_service(0x51));
    exit_with(0,0x6100,0); CHECK(!left() && !run() && (ctl()>>32)==0x51 && in_service(0x51)); /* delivered again */
    /* The same when the interrupt was already being re-injected through EVENTINJ. */
    cold(StockEvtCpuNrips); request(0x51); CHECK(!run() && in_service(0x51));
    exit_with(UINT64_C(0x80000051),0x6000,1); CHECK(!left() && !run() && inj()==UINT64_C(0x80000051));
    exit_with(UINT64_C(0x80000051),0x6000,0); CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,13,0x28));
    CHECK(requested(0x51) && !in_service(0x51) && !run() && inj()==UINT64_C(0x0000002880000b0d));
    cold(StockEvtCpuNrips);                                      /* an interrupt this APIC never accepted stops */
    exit_with(UINT64_C(0x80000051),0x6000,0); CHECK(!left());
    CHECK((stop=stock_event_exception(&ev,vmcb,&apic,13,2))!=0 && !strcmp(stop,"INTERRUPT REQUEUE"));
    cold(StockEvtCpuNrips);                                      /* #GP during NMI delivery */
    exit_with(UINT64_C(0x80000202),0x6000,0); CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,13,0x10));
    CHECK(ev.nmi_pending && !ev.nmi_blocked && !run() && inj()==UINT64_C(0x0000001080000b0d));
    exit_with(0,0x6200,0); CHECK(!left() && !run() && inj()==UINT64_C(0x80000202));
    /* The double-fault rule, APM vol. 2 §8.2.9 Table 8-3. The two rows whose
     * second exception is #PF pin the rule for a caller that intercepts
     * #PF; under the stock policy the processor applies them itself and
     * the #DF of the first one arrives as the last row does. */
    static const struct { uint64_t first; unsigned second; uint64_t expect; } pair[]={
        {UINT64_C(0x0000001880000b0d),11,UINT64_C(0x80000b08)},  /* #GP + #NP -> #DF(0) */
        {UINT64_C(0x0000000280000b0e),14,UINT64_C(0x80000b08)},  /* #PF + #PF -> #DF(0) */
        {UINT64_C(0x0000000280000b0e),13,UINT64_C(0x80000b08)},  /* #PF + #GP -> #DF(0) */
        {UINT64_C(0x80000300),0,UINT64_C(0x80000b08)},           /* #DE + #DE -> #DF(0) */
        {UINT64_C(0x0000001880000b0d),14,UINT64_C(0x0000007700000b0e)|STOCK_EVENT_VALID}, /* #GP + #PF: serial */
        {UINT64_C(0x0000000280000b0e),1,UINT64_C(0x80000301)},   /* #PF + #DB: serial */
        {UINT64_C(0x80000306),13,UINT64_C(0x0000007780000b0d)},  /* #UD + #GP: serial */
        {UINT64_C(0x0000001880000b0d),8,UINT64_C(0x80000b08)},   /* the CPU already resolved #DF */
        {UINT64_C(0x0000000280000b0e),8,UINT64_C(0x80000b08)},   /* ... also #PF + #PF, with the first #PF recorded */
    };
    for (unsigned n=0;n<sizeof(pair)/sizeof(pair[0]);++n) {
        cold(StockEvtCpuNrips); exit_with(pair[n].first,0x7000,0);
        CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,pair[n].second,0x77));
        CHECK(!run() && inj()==pair[n].expect);
    }
    cold(StockEvtCpuNrips); exit_with(UINT64_C(0x80000b08),0x7000,0);
    CHECK(!left() && (stop=stock_event_exception(&ev,vmcb,&apic,13,0))!=0 && !strcmp(stop,"GUEST TRIPLE FAULT"));

    /* Control gate: only the shapes this module writes are admitted. */
    CHECK(stock_event_int_ctl_legal(StockEvtVIntrMasking|0xf) && !stock_event_int_ctl_legal(0));
    CHECK(!stock_event_int_ctl_legal(StockEvtVIntrMasking|0x10) && !stock_event_int_ctl_legal(StockEvtVIntrMasking|(1u<<31)));
    CHECK(!stock_event_int_ctl_legal(StockEvtVIntrMasking|(1u<<9)) && !stock_event_int_ctl_legal(StockEvtVIntrMasking|(1u<<25)));
    CHECK(!stock_event_int_ctl_legal(StockEvtVIntrMasking|StockEvtVNmi));
    CHECK(!stock_event_int_ctl_legal((UINT64_C(0x51)<<32)|StockEvtVIntrMasking|StockEvtVIrq|(4u<<16)));
    CHECK(!stock_event_int_ctl_legal((UINT64_C(0x0f)<<32)|StockEvtVIntrMasking|StockEvtVIrq));
    CHECK(!stock_event_int_ctl_legal((UINT64_C(0x51)<<32)|StockEvtVIntrMasking|StockEvtVIrq|StockEvtVIgnTpr|StockEvtVPrio));
    CHECK(!stock_event_int_ctl_legal((UINT64_C(0x51)<<32)|StockEvtVIntrMasking));
    CHECK(!stock_event_controls_legal(StockEvtVIntrMasking,FIXED3|StockEvtVintrIntercept,FIXED3));
    CHECK(!stock_event_controls_legal(StockEvtVIntrMasking|StockEvtVIrq|StockEvtVIgnTpr|StockEvtVPrio,FIXED3,FIXED3));
    CHECK(!stock_event_controls_legal(StockEvtVIntrMasking,FIXED3^1u,FIXED3) && !stock_event_controls_legal(StockEvtVIntrMasking,FIXED3,FIXED3|StockEvtVintrIntercept));
    CHECK(stock_event_controls_legal(StockEvtVIntrMasking,FIXED3|StockEvtIretIntercept,FIXED3));
    /* With the state, each dynamic intercept is admitted exactly while it is requested. */
    cold(StockEvtCpuNrips); CHECK(!run() && icpt()==FIXED3);
    CHECK(!stock_event_entry_legal(&ev,ctl(),FIXED3|StockEvtIretIntercept,FIXED3));     /* no NMI handler is running */
    apic.nmi=1; CHECK(!run() && ev.nmi_blocked && icpt()==(FIXED3|StockEvtIretIntercept));
    CHECK(!stock_event_entry_legal(&ev,ctl(),FIXED3,FIXED3));                           /* its IRET must be watched */
    exit_with(0,0x5040,0); CHECK(!left() && stock_event_exit(&ev,vmcb,0x74,&stop) && !stop);
    CHECK(!stock_event_entry_legal(&ev,ctl(),icpt(),FIXED3) && !run() && icpt()==FIXED3); /* stale until the next enter */
    cold(StockEvtCpuNrips); request(0x51); STOCK_EVT(uint64_t,StockEvtRflags)=2;
    CHECK(!run() && ev.window); ev.window=0;
    CHECK(gate() && !stock_event_entry_legal(&ev,ctl(),icpt(),FIXED3));                 /* a window nobody requested */
    /* An offer must be the recorded vector and masked by V_TPR at entry; a vector in V_IRQ that
     * the state neither accepted nor offered refuses the entry. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50; CHECK(!run() && ev.deferred);
    CHECK(!stock_event_entry_legal(&ev,ctl()-1,icpt(),FIXED3));                         /* V_TPR 4: taken at once */
    CHECK(!stock_event_entry_legal(&ev,ctl()^(UINT64_C(1)<<32),icpt(),FIXED3));         /* vector 50h, same class */
    ev.deferred=0; CHECK(gate() && !stock_event_entry_legal(&ev,ctl(),icpt(),FIXED3));
    ev.deferred=1; ev.armed=1; CHECK(!stock_event_entry_legal(&ev,ctl(),icpt(),FIXED3)); /* never both */
    /* VMCB 000h: the static vector, plus the CR8-write bit exactly while the state recorded a
     * sub-class; never the CR8-read bit. */
    cold(StockEvtCpuNrips); CHECK(!run() && stock_event_cr_legal(&ev,FIXED0,FIXED0));
    CHECK(!stock_event_cr_legal(&ev,FIXED0|StockEvtCr8WriteIntercept,FIXED0) && !stock_event_cr_legal(&ev,FIXED0|StockEvtCr8ReadIntercept,FIXED0));
    CHECK(!stock_event_cr_legal(&ev,0,FIXED0) && !stock_event_cr_legal(&ev,FIXED0|StockEvtCr8WriteIntercept,FIXED0|StockEvtCr8WriteIntercept));
    apic.tpr=0x01; CHECK(!run() && stock_event_cr_legal(&ev,FIXED0|StockEvtCr8WriteIntercept,FIXED0) && !stock_event_cr_legal(&ev,FIXED0,FIXED0));
    CHECK(!stock_event_cr_legal(&ev,FIXED0|StockEvtCr8WriteIntercept|StockEvtCr8ReadIntercept,FIXED0));
    /* AVIC is a recorded gate only. */
    cold(StockEvtCpuNrips); CHECK(stock_event_avic_reported(&ev)==0);
    cold(StockEvtCpuAvic|StockEvtCpuX2Avic); CHECK(stock_event_avic_reported(&ev)==3 && !run() && !(ctl()&(3u<<30)));

    /* INT1 (ICEBP): the #DB of an INT1 is the only vector 1 exception that
     * is delivered while the #DB intercept is set (APM vol. 2 §15.12.2).
     * Interrupted, it is queued like any trap and reported as due; the two
     * code bytes around the saved RIP then decide. */
    const uint64_t db=UINT64_C(0x80000301);
    const uint32_t all=0xffffffffu;
    static const struct { int readable; unsigned before, at; int verdict; } bytes[]={
        {1,0x00,0xf1,StockInt1Reexecute},  /* RIP is the INT1: it did not retire */
        {1,0x48,0xf1,StockInt1Reexecute},
        {1,0xf1,0x90,StockInt1Retired},    /* RIP follows the INT1: a trap, as the manual reads */
        {1,0xf1,0x00,StockInt1Retired},
        {1,0xf1,0xf1,StockInt1Ambiguous},  /* either reading: never dropped */
        {1,0x90,0x90,StockInt1Neither},
        {1,0x00,0x66,StockInt1Neither},    /* a prefix at RIP is not taken for the opcode */
        {1,0x00,0xcc,StockInt1Neither},
        {0,0x00,0xf1,StockInt1Unread},     /* unread bytes decide nothing */
        {0,0xf1,0x90,StockInt1Unread},
    };
    for (unsigned n=0;n<sizeof(bytes)/sizeof(bytes[0]);++n) {
        cold(StockEvtCpuNrips); STOCK_EVT(uint32_t,StockEvtExceptions)=all;
        CHECK(!run() && !inj() && ev.db_intercept==1);
        exit_with(db,0x7305,0);
        CHECK(!left() && stock_event_int1_due(&ev) && ev.queued==db && ev.reinjected==1 && !ev.reexecuted);
        CHECK(stock_event_int1(&ev,bytes[n].readable,bytes[n].before,bytes[n].at)==bytes[n].verdict);
        CHECK(!stock_event_int1_due(&ev) && ev.int1_exits==1);
        if (bytes[n].verdict==StockInt1Reexecute) {
            CHECK(!ev.queued && !ev.reinjected && ev.reexecuted==1 && !run() && !inj());
            CHECK(STOCK_EVT(uint64_t,StockEvtRip)==0x7305); /* the instruction executes again */
        } else {
            CHECK(ev.queued==db && ev.reinjected==1 && !ev.reexecuted && !run() && inj()==db);
        }
        /* Decided once: a second call changes nothing. */
        CHECK(stock_event_int1(&ev,1,0x00,0xf1)==StockInt1None && ev.int1_exits==1);
    }
    /* Not decided at all: the #DB is injected again, as before. */
    cold(StockEvtCpuNrips); STOCK_EVT(uint32_t,StockEvtExceptions)=all; CHECK(!run());
    exit_with(db,0x7305,0); CHECK(!left() && stock_event_int1_due(&ev) && !run() && inj()==db);
    /* ...and the next exit without an interrupted delivery is not due. */
    exit_with(0,0x7306,0); CHECK(!left() && !stock_event_int1_due(&ev) && !ev.queued);
    CHECK(stock_event_int1(&ev,1,0x00,0xf1)==StockInt1None && !ev.int1_exits);
    /* Not an INT1, never due, whatever the bytes are:
     * - the entry did not intercept #DB (the one in which the caller injects
     *   a #DB): a single-step or breakpoint #DB can be delivered there; */
    cold(StockEvtCpuNrips); STOCK_EVT(uint32_t,StockEvtExceptions)=all&~2u;
    CHECK(!run() && !ev.db_intercept);
    exit_with(db,0x7305,0);
    CHECK(!left() && !stock_event_int1_due(&ev) && ev.queued==db);
    CHECK(stock_event_int1(&ev,1,0x00,0xf1)==StockInt1None && ev.queued==db && !run() && inj()==db);
    /*   the state is the one of the entry just left, not of an earlier one; */
    exit_with(0,0x7306,0); CHECK(!left());
    STOCK_EVT(uint32_t,StockEvtExceptions)=all; CHECK(!run() && ev.db_intercept==1);
    exit_with(0,0x7307,0); CHECK(!left());
    STOCK_EVT(uint32_t,StockEvtExceptions)=all&~2u; CHECK(!run() && !ev.db_intercept);
    exit_with(db,0x7308,0); CHECK(!left() && !stock_event_int1_due(&ev) && ev.queued==db);
    /* - a #DB this file injected (a reflected single-step trap) whose own
     *   delivery is interrupted: the same image again, once; */
    cold(StockEvtCpuNrips); STOCK_EVT(uint32_t,StockEvtExceptions)=all;
    exit_with(0,0x7400,0); CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,1,0));
    CHECK(!run() && inj()==db);
    exit_with(db,0x7400,0);
    CHECK(!left() && !stock_event_int1_due(&ev) && ev.queued==db && ev.reinjected==1 && !run() && inj()==db);
    exit_with(0,0x7401,0); CHECK(!left() && !ev.queued && !run() && !inj());
    /* - INT 1 (CD 01) is a software interrupt, type 4, and re-executes;
     *   other exception vectors, and vector 1 as an external interrupt or
     *   in an NMI image, are queued. */
    cold(StockEvtCpuNrips); STOCK_EVT(uint32_t,StockEvtExceptions)=all; CHECK(!run());
    exit_with(UINT64_C(0x80000401),0x7500,0); CHECK(!left() && !stock_event_int1_due(&ev) && !ev.queued && ev.reexecuted==1);
    static const uint64_t other[]={UINT64_C(0x80000306),UINT64_C(0x80000300),UINT64_C(0x0000001880000b0d),
                                   UINT64_C(0x80000001),UINT64_C(0x80000201)};
    for (unsigned n=0;n<sizeof(other)/sizeof(other[0]);++n) {
        cold(StockEvtCpuNrips); STOCK_EVT(uint32_t,StockEvtExceptions)=all; CHECK(!run());
        exit_with(other[n],0x7600,0);
        CHECK(!left() && !stock_event_int1_due(&ev) && ev.queued==other[n]);
        CHECK(stock_event_int1(&ev,1,0x00,0xf1)==StockInt1None && ev.queued==other[n]);
    }
    CHECK(!real_mode());
    CHECK(!given_up());
    CHECK(!delays());
    CHECK(!forced());
    puts("stock event: EVENTINJ kinds and refusals, EXITINTINFO re-injection, entry given up, interrupted INT1, #DF combine, PPR, shadow, VINTR window, NMI blocking, vNMI gate; authored VMCB, no VMRUN: PASS");
    return 0;
}
