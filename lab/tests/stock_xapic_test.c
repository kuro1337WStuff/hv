/** @file Host control for the single-BSP stock xAPIC model. No APIC passthrough or SVM.
 * Drives stock_apic_mmio() directly: the board binding in stock_pei_mmio()
 * (RAM owner and clock gates) belongs to stock_pei_ports_test.c. */
#include <stdio.h>
#include "../../firmware/stock_xapic.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
static uint64_t ns;
typedef struct { StockXapic apic; } Board;
static int stock_pei_mmio(Board *b, uint64_t gpa, unsigned bytes, int input, uint32_t *value)
{ return stock_apic_mmio(&b->apic,ns,gpa,bytes,input,value); }
static int put(Board *b, unsigned r, uint32_t v)
{ return stock_pei_mmio(b,STOCK_APIC_BASE+r,4,0,&v); }
static int get(Board *b, unsigned r, uint32_t expected)
{ uint32_t v=~expected; return stock_pei_mmio(b,STOCK_APIC_BASE+r,4,1,&v) && v==expected; }

int main(void)
{
    Board b={STOCK_XAPIC_COLD};
    StockXapic *a=&b.apic; uint32_t guard=0xbaddecaf;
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
    /* A divide change restarts the count from the write (base c26ac33
     * behaviour). */
    CHECK(!put(&b,0x390,0) && !put(&b,0x3e0,4));
    CHECK(put(&b,0x3e0,0) && get(&b,0x390,10) && put(&b,0x3e0,0xb) && get(&b,0x390,10));
    CHECK(put(&b,0x380,0) && put(&b,0x320,0x55) && put(&b,0x380,3));
    ns+=3; CHECK(get(&b,0x390,0) && stock_apic_accept(a,0x55) && put(&b,0xb0,0));
    ns+=30; CHECK(get(&b,0x390,0) && !stock_apic_pending(a) && !stock_apic_deadline(a));
    CHECK(!stock_pei_mmio(&b,STOCK_APIC_BASE+0x321,4,1,&guard) && guard==0xbaddecaf);
    CHECK(!stock_pei_mmio(&b,STOCK_APIC_BASE+0x320,8,1,&guard) && guard==0xbaddecaf);
    CHECK(!stock_pei_mmio(&b,STOCK_APIC_BASE+4096+0x320,4,1,&guard));
    --ns; CHECK(!put(&b,0x380,2)); ++ns; CHECK(get(&b,0x380,3));
    ns=UINT64_MAX-2; CHECK(put(&b,0x380,3) && !stock_apic_deadline(a));
    /* The timer mode changes under a nonzero initial count (APM vol. 2
     * §16.4.1, physical p. 1130), as Windows does it when it arms its clock. */
    { Board c={STOCK_XAPIC_COLD}; StockXapic *p=&c.apic; ns=1000;
      CHECK(put(&c,0xf0,0x1ff) && put(&c,0x3e0,0xb) && put(&c,0x320,0x20042) && put(&c,0x380,100));
      /* Periodic to one-shot in the third period: its rest runs, one edge, then the end. */
      ns+=230; CHECK(get(&c,0x390,70) && stock_apic_pending(p)==0x42 && stock_apic_accept(p,0x42) && put(&c,0xb0,0));
      CHECK(put(&c,0x320,0x43) && get(&c,0x320,0x43) && get(&c,0x380,100) && get(&c,0x390,70) && stock_apic_deadline(p)==ns+70);
      ns+=69; CHECK(get(&c,0x390,1) && !stock_apic_pending(p));
      ns+=1; CHECK(get(&c,0x390,0) && stock_apic_pending(p)==0x43 && stock_apic_accept(p,0x43) && put(&c,0xb0,0) && !stock_apic_deadline(p));
      ns+=500; CHECK(get(&c,0x390,0) && !stock_apic_pending(p));
      /* The ended one-shot made periodic: it stands until 380h is written, whatever comes between. */
      CHECK(put(&c,0x320,0x20044) && get(&c,0x390,0) && !stock_apic_deadline(p));
      ns+=1000; CHECK(get(&c,0x390,0) && !stock_apic_pending(p) && put(&c,0x320,0x44) && put(&c,0x3e0,0) && get(&c,0x390,0));
      CHECK(put(&c,0x320,0x20044) && put(&c,0x3e0,0xb) && get(&c,0x390,0) && !stock_apic_deadline(p));
      CHECK(put(&c,0x380,100) && get(&c,0x390,100) && stock_apic_deadline(p)==ns+100);
      ns+=250; CHECK(get(&c,0x390,50) && stock_apic_accept(p,0x44) && put(&c,0xb0,0));
      /* At a period's end the timer has just been loaded: one full period more. */
      ns+=50; CHECK(put(&c,0x320,0x45) && get(&c,0x390,100) && stock_apic_accept(p,0x44) && put(&c,0xb0,0));
      ns+=99; CHECK(!stock_apic_pending(p)); ns+=1; CHECK(get(&c,0x390,0) && stock_apic_accept(p,0x45) && put(&c,0xb0,0));
      /* One-shot to periodic before its end: it goes on and is loaded again. */
      CHECK(put(&c,0x380,100)); ns+=40; CHECK(put(&c,0x320,0x20046) && get(&c,0x390,60) && stock_apic_deadline(p)==ns+60);
      ns+=60; CHECK(get(&c,0x390,100) && stock_apic_accept(p,0x46) && put(&c,0xb0,0) && stock_apic_deadline(p)==ns+100);
      /* Made periodic at the very moment a one-shot reaches zero: it has ended. */
      CHECK(put(&c,0x320,0x48) && put(&c,0x380,100)); ns+=100;
      CHECK(put(&c,0x320,0x20048) && get(&c,0x390,0) && !stock_apic_deadline(p) && stock_apic_accept(p,0x48) && put(&c,0xb0,0));
      /* Masked, with a divide of 4, and the mode changed twice at one moment. */
      CHECK(put(&c,0x320,0x30046) && put(&c,0x3e0,1) && put(&c,0x380,100)); ns+=530;
      CHECK(get(&c,0x390,68) && put(&c,0x320,0x10046) && put(&c,0x320,0x30046) && put(&c,0x320,0x47) && get(&c,0x390,68));
      CHECK(stock_apic_deadline(p)==ns+270); ns+=270; CHECK(get(&c,0x390,0) && stock_apic_accept(p,0x47) && put(&c,0xb0,0));
      /* Windows' order: 320h in the other mode, 3E0h, 380h. */
      CHECK(put(&c,0x320,0x200d1) && put(&c,0x3e0,0xb) && put(&c,0x380,1000)); ns+=10;
      CHECK(put(&c,0x320,0xd1) && put(&c,0x3e0,0xb) && put(&c,0x380,20) && stock_apic_deadline(p)==ns+20);
      ns+=20; CHECK(get(&c,0x390,0) && stock_apic_accept(p,0xd1) && put(&c,0xb0,0) && !stock_apic_deadline(p)); }
    /* PPR (APM vol. 2 Figure 16-27): TPR with its sub-class while TPR's class
     * is not below the in-service class, else the in-service class alone. */
    { Board c={STOCK_XAPIC_COLD}; StockXapic *p=&c.apic; ns=0;
      CHECK(get(&c,0xe0,0xffffffff));                           /* reset DFR: flat model */
      CHECK(put(&c,0xf0,0x1ff) && put(&c,0x80,0x35) && get(&c,0xa0,0x35) && get(&c,0x90,0x35));
      /* Self-IPI: shorthand self, all-including-self, physical ID 0 and broadcast. */
      CHECK(put(&c,0x300,0x40061) && get(&c,0x230,2) && stock_apic_pending(p)==0x61);
      CHECK(get(&c,0x90,0x60));                                 /* APR: a requested class above TPR, no sub-class */
      CHECK(stock_apic_accept(p,0x61) && get(&c,0xa0,0x60) && get(&c,0x90,0x60) && put(&c,0x80,0x62) && get(&c,0xa0,0x62));
      CHECK(get(&c,0x90,0x62) && put(&c,0x80,0x75) && get(&c,0xa0,0x75) && put(&c,0x80,0));
      /* In service is not overtaken by the same class; requeue returns it to IRR. */
      CHECK(put(&c,0x300,0x80065) && !stock_apic_pending(p) && put(&c,0x300,0x000a2) && stock_apic_pending(p)==0xa2);
      CHECK(!stock_apic_requeue(p,0xa2) && !stock_apic_requeue(p,5) && stock_apic_requeue(p,0x61));
      CHECK(get(&c,0x130,0) && get(&c,0x230,0x22) && !stock_apic_requeue(p,0x61));
      /* All-excluding-self and another physical ID reach nobody on this board. */
      CHECK(put(&c,0x300,0xc0071) && put(&c,0x310,0x01000000) && put(&c,0x300,0x00072) && get(&c,0x230,0x22));
      /* Logical flat: LDR 01h matches destination 03h, not 02h. Cluster: same cluster and member bit. */
      CHECK(put(&c,0xd0,0x01000000) && put(&c,0xe0,0xffffffff) && put(&c,0x310,0x02000000) && put(&c,0x300,0x00873));
      CHECK(get(&c,0x230,0x22) && put(&c,0x310,0x03000000) && put(&c,0x300,0x00873) && get(&c,0x230,0x80022));
      /* Logical destination 00h has no common bit: nobody (the base delivered it as "ID 0"). */
      CHECK(put(&c,0x310,0) && put(&c,0x300,0x00875) && get(&c,0x230,0x80022));
      /* Lowest priority: only logical flat; not physical, not with a shorthand, not in the cluster model. */
      CHECK(put(&c,0x300,0x00175) && put(&c,0x300,0x40175) && get(&c,0x230,0x80022));
      CHECK(put(&c,0x310,0x01000000) && put(&c,0x300,0x00975) && get(&c,0x230,0x280022));
      CHECK(put(&c,0xe0,0x00000000) && get(&c,0xe0,0x0fffffff) && put(&c,0xd0,0x21000000) && put(&c,0x310,0x31000000) && put(&c,0x300,0x00874));
      CHECK(get(&c,0x230,0x280022) && put(&c,0x310,0x23000000) && put(&c,0x300,0x00976) && get(&c,0x230,0x280022));
      CHECK(put(&c,0x300,0x00874) && get(&c,0x230,0x380022));
      /* Illegal fixed vector is a send error; NMI needs an explicit destination (Table 16-4). */
      CHECK(put(&c,0x280,0) && get(&c,0x280,0) && put(&c,0x300,0x4000f) && put(&c,0x280,0) && get(&c,0x280,0x20));
      CHECK(put(&c,0x300,0x40400) && !p->nmi && put(&c,0x310,0x05000000) && put(&c,0xe0,0xffffffff) && put(&c,0x300,0x00400) && !p->nmi);
      CHECK(put(&c,0x310,0) && put(&c,0x300,0x00400) && p->nmi==1 && get(&c,0x300,0x00400));
      /* EOI with nothing in service changes nothing. */
      CHECK(put(&c,0xb0,0) && put(&c,0xb0,0) && put(&c,0xb0,0) && get(&c,0x100,0) && get(&c,0x230,0x380022)); }
    /* A request that only TPR masks: the candidate. It changes neither PPR,
     * APR's task part, IRR nor ISR; stock_apic_take is the acknowledge of a
     * vector the processor took once TPR allowed it, whatever TPR is by then,
     * and it refuses what is not requested or not above the in-service class. */
    { Board c={STOCK_XAPIC_COLD}; StockXapic *p=&c.apic; ns=0;
      CHECK(put(&c,0xf0,0x1ff) && put(&c,0x80,0x5a) && put(&c,0x300,0x40051));
      CHECK(!stock_apic_pending(p) && stock_apic_candidate(p)==0x51 && !stock_apic_accept(p,0x51));
      CHECK(get(&c,0xa0,0x5a) && get(&c,0x80,0x5a) && get(&c,0x220,0x20000) && get(&c,0x120,0));
      CHECK(put(&c,0x80,0x40) && stock_apic_pending(p)==0x51 && stock_apic_candidate(p)==0x51); /* same vector once unmasked */
      CHECK(put(&c,0x80,0xf0) && !stock_apic_pending(p) && stock_apic_candidate(p)==0x51);      /* TPR 15 masks, it stays the candidate */
      CHECK(!stock_apic_take(p,0x52) && !stock_apic_take(p,0x41) && !stock_apic_take(p,5) && !stock_apic_take(p,256));
      CHECK(get(&c,0x220,0x20000) && get(&c,0x120,0));
      CHECK(stock_apic_take(p,0x51) && get(&c,0x220,0) && get(&c,0x120,0x20000) && !stock_apic_take(p,0x51));
      CHECK(get(&c,0xa0,0xf0) && put(&c,0x80,0x20) && get(&c,0xa0,0x50));                       /* in service: PPR as after any acceptance */
      /* Same or lower class than the one in service: neither candidate nor takable. */
      CHECK(put(&c,0x300,0x4005f) && put(&c,0x300,0x40042) && !stock_apic_candidate(p) && !stock_apic_take(p,0x5f) && !stock_apic_take(p,0x42));
      CHECK(put(&c,0x300,0x40061) && stock_apic_candidate(p)==0x61 && stock_apic_pending(p)==0x61);
      CHECK(put(&c,0xb0,0) && stock_apic_candidate(p)==0x61 && put(&c,0x80,0x60) && stock_apic_candidate(p)==0x61 && !stock_apic_pending(p));
      /* A software-disabled APIC has no candidate. */
      p->svr=0xff; CHECK(!stock_apic_candidate(p)); p->svr=0x1ff;
      CHECK(stock_apic_take(p,0x61) && get(&c,0x130,2) && get(&c,0xa0,0x60)); }
    /* APIC ID, offset 20h: k << 24 on vCPU k and read-only. A physical
     * destination is the sender itself only when it is that ID. */
    { static const uint32_t id[]={0,1,2,8,254};
      for (unsigned i=0;i<sizeof(id)/sizeof(id[0]);++i) {
          Board c={STOCK_XAPIC_COLD}; c.apic.id=id[i]; ns=0;
          CHECK(get(&c,0x20,id[i]<<24) && !put(&c,0x20,0) && !put(&c,0x20,id[i]<<24) && get(&c,0x20,id[i]<<24));
          CHECK(put(&c,0xf0,0x1ff) && put(&c,0x310,id[i]<<24) && put(&c,0x300,0x51) && get(&c,0x220,0x20000));
          CHECK(put(&c,0x310,((id[i]+2)&0xff)<<24) && put(&c,0x300,0x52) && get(&c,0x220,0x20000));
      } }
    puts("stock xAPIC: SEC mask sequence, elapsed count, vector refusal, priority, PPR, self-IPI, NMI latch, requeue, TPR-masked candidate and take, IRR/ISR and EOI; no vCPU entry: PASS");
    return 0;
}
