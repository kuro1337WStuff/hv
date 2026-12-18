/** @file Host control for firmware/stock_event.h on an authored VMCB page.
 * No SVM, privileged instruction, media or VM: every "exit" below is a set
 * of VMCB fields written by this test, so it proves the software decisions
 * only, not what a processor reports.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_event_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_event.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
#define FIXED3 0x7d4ec00fu /* any static vector with bits 4 and 20 clear */
static _Alignas(4096) uint8_t page[4096];
static uint8_t *const vmcb=page;
static StockEvents ev;
static StockXapic apic;

static void cold(uint32_t features)
{
    static const StockXapic reset=STOCK_XAPIC_COLD;
    memset(page,0,sizeof(page)); apic=reset; apic.svr=0x1ff;
    STOCK_EVT(uint32_t,StockEvtCrIntercepts)=(1u<<8)|(1u<<20)|(1u<<24);
    STOCK_EVT(uint32_t,StockEvtIntercepts3)=FIXED3;
    STOCK_EVT(uint64_t,StockEvtIntCtl)=StockEvtVIntrMasking;
    STOCK_EVT(uint64_t,StockEvtRflags)=0x202; STOCK_EVT(uint64_t,StockEvtRip)=0x1000;
    stock_event_init(&ev,features);
}
static void request(unsigned v) { apic.irr[v>>5]|=UINT32_C(1)<<(v&31); }
static int in_service(unsigned v) { return (apic.isr[v>>5]>>(v&31))&1; }
static int requested(unsigned v) { return (apic.irr[v>>5]>>(v&31))&1; }
static uint64_t inj(void) { return STOCK_EVT(uint64_t,StockEvtInject); }
static uint64_t ctl(void) { return STOCK_EVT(uint64_t,StockEvtIntCtl); }
static uint32_t icpt(void) { return STOCK_EVT(uint32_t,StockEvtIntercepts3); }
static int gate(void) { return stock_event_controls_legal(ctl(),icpt(),FIXED3); }
/* What VMRUN + #VMEXIT do to the fields this module reads. */
static void exit_with(uint64_t exitintinfo, uint64_t rip, int virq_taken)
{
    STOCK_EVT(uint64_t,StockEvtExitIntInfo)=exitintinfo;
    STOCK_EVT(uint64_t,StockEvtRip)=rip;
    if (virq_taken) STOCK_EVT(uint32_t,StockEvtIntCtl)&=~(uint32_t)StockEvtVIrq;
}
/* Every entry must leave the control fields in a shape the per-entry gate admits. */
static const char *run(void)
{
    const char *stop=stock_event_enter(&ev,vmcb,&apic);
    return !stop && !(gate() && stock_event_entry_legal(&ev,ctl(),icpt(),FIXED3)) ? "GATE REJECTS ENTER" : stop;
}
static const char *left(void) { return stock_event_exited(&ev,vmcb,&apic); }
static uint64_t image(unsigned type, unsigned vector, int has_error, uint32_t error)
{
    uint64_t i=0; return stock_event_encode(type,vector,has_error,error,&i) ? i : 0;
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
     * stock policy no longer intercepts #PF, #BP or #OF. Scenarios below
     * that used an intercepted #PF as the example now use #GP, which still
     * exits; the #BP ones stay, because the layer still reflects #BP and
     * #OF for a caller that intercepts them.) */
    cold(StockEvtCpuNrips);
    exit_with(0,0x3000,0); CHECK(!left() && !stock_event_exception(&ev,vmcb,&apic,13,6));
    CHECK(!run() && inj()==UINT64_C(0x0000000680000b0d));
    CHECK(!stock_event_fast_tpr(&ev,&apic));                     /* one VMRUN per submitted event */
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

    /* Row 3 / negative: a request at or below PPR is not delivered; one in service is not overtaken. */
    cold(StockEvtCpuNrips); request(0x51); apic.tpr=0x50;
    CHECK(!run() && ctl()==(StockEvtVIntrMasking|5u) && !inj() && requested(0x51) && !in_service(0x51) && gate());
    CHECK(!stock_event_fast_tpr(&ev,&apic));                     /* only TPR masks it: C must see the CR8 write */
    apic.tpr=0x40; CHECK(stock_event_fast_tpr(&ev,&apic)==&apic.tpr);
    CHECK(!run() && ctl()==((UINT64_C(0x51)<<32)|StockEvtVIntrMasking|StockEvtVIrq|(5u<<16)|4u));
    CHECK(in_service(0x51) && !requested(0x51) && !inj() && icpt()==FIXED3 && gate());
    CHECK(ev.armed && !stock_event_fast_tpr(&ev,&apic));         /* the asm loop never sees an armed vector */
    exit_with(0,0x1000,0);                                       /* e.g. physical INTR first: not taken yet */
    request(0x5f); request(0x42);
    CHECK(!left() && !run() && (ctl()>>32)==0x51 && requested(0x5f) && requested(0x42) && gate());
    exit_with(0,0x1100,1);                                       /* taken */
    CHECK(!left() && !run() && ctl()==(StockEvtVIntrMasking|4u) && requested(0x5f) && !in_service(0x5f));
    CHECK(!ev.armed && stock_event_fast_tpr(&ev,&apic)==&apic.tpr); /* 5Fh is held by ISR, not by TPR */
    apic.svr=0xff; request(0xe1); CHECK(stock_event_fast_tpr(&ev,&apic)==&apic.tpr && !run() && !(ctl()&StockEvtVIrq));
    apic.svr=0x1ff; apic.irr[7]=0;                               /* software-disabled APIC delivers nothing */
    request(0x61);                                               /* a higher class may nest */
    CHECK(!run() && (ctl()>>32)==0x61 && in_service(0x61) && in_service(0x51));
    exit_with(0,0x1200,1); CHECK(!left());
    apic.isr[3]=0;                                               /* EOI of 61h */
    CHECK(!run() && !(ctl()&StockEvtVIrq) && requested(0x5f));  /* 51h still in service */
    apic.isr[2]=0;                                               /* EOI of 51h */
    CHECK(!run() && (ctl()>>32)==0x5f && in_service(0x5f));
    exit_with(0,0x1300,1); CHECK(!left()); apic.isr[2]=0;
    CHECK(!run() && !(ctl()&StockEvtVIrq) && requested(0x42));   /* class 4 is not above TPR class 4 */
    apic.tpr=0x30;
    CHECK(!run() && (ctl()>>32)==0x42 && ((ctl()>>16)&0xf)==4 && (ctl()&0xf)==3);
    /* V_TPR follows the APIC TPR; a guest CR8 write is copied back only when it is not intercepted. */
    cold(StockEvtCpuNrips); apic.tpr=0xa3; CHECK(!run() && (ctl()&0xff)==0xa);
    STOCK_EVT(uint8_t,StockEvtIntCtl)=0x0c; exit_with(0,0x1000,0); CHECK(!left() && apic.tpr==0xa3);
    STOCK_EVT(uint32_t,StockEvtCrIntercepts)&=~(uint32_t)StockEvtCr8WriteIntercept;
    CHECK(!left() && apic.tpr==0xc0 && !run() && (ctl()&0xff)==0xc);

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
    /* The window is dropped when the request disappears, and 64h without a request stops. */
    cold(StockEvtCpuNrips); request(0x51); STOCK_EVT(uint64_t,StockEvtRflags)=2;
    CHECK(!run() && ev.window); apic.tpr=0x60;
    CHECK(!run() && !ev.window && icpt()==FIXED3 && ctl()==(StockEvtVIntrMasking|6u));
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
    puts("stock event: EVENTINJ kinds and refusals, EXITINTINFO re-injection, interrupted INT1, #DF combine, PPR, shadow, VINTR window, NMI blocking, vNMI gate; authored VMCB, no VMRUN: PASS");
    return 0;
}
