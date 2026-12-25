/* Host test of firmware/ip_smp.h.
 *
 * First the tables and the pure parts, one row for each rule. Offsets, bits and message
 * formats are written here from AMD APM vol. 2 (24593 Rev. 3.46), physical pp. 993-994,
 * 1016-1017, 1136-1140, 1154-1156, 1241-1249, and MP Specification 1.4, PDF p. 78, not
 * taken from the header.
 *
 * Then the shared words: two or three processors run the functions against each other in
 * every order of their shared accesses. Each processor is a fiber, IP_SMP_STEP() gives the
 * turn back, and the driver goes through all choices. It does not go on from a state it has
 * been in: shared words, registers and stacks, known by a hash of 64 bits. A state that
 * comes back within one order is a wait without an end, and fails. An access counts as done
 * at once, so a store that a processor still holds back is not modelled.
 *
 * Nor are fixed interrupts, their priorities and time. A wait ends here when its condition can
 * come, however late: that a stream of messages holds back another one until a bound is over
 * (trial 438, eight processors) only a machine shows.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_smp_test.c */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void step(void);
#define IP_SMP_STEP() step()
#include "../../firmware/ip_smp.h"

static const char *scene="tables";
#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s (%s)\n",__LINE__,#x,scene); exit(1); } } while (0)

enum { Most=3, Deep=1000, Slots=1<<22 };
static __declspec(align(4096)) uint8_t vmcb[Most][4096];
static void put(unsigned at, uint64_t v) { memcpy(vmcb[0]+at,&v,8); }
static uint64_t get(unsigned at) { uint64_t v; memcpy(&v,vmcb[0]+at,8); return v; }

/* ---- the driver ---- */
/** Everything that more than one processor sees. */
typedef struct {
    IpSmpBoard b;
    IpSmpCpu c[Most];
    long map;         /* version of the nested map */
    long tlb[Most];   /* the version this processor's TLB holds */
    long guest[Most]; /* in guest mode */
    long latch[Most]; /* an NMI is held, bit 0 a kick, bit 1 the guest's; two merge, which is assumed here */
    long sx[Most];    /* a redirected INIT has arrived */
    long init[Most];  /* in the INIT state */
    long real[Most];  /* R_INIT is 0: the next INIT is a real one */
    long over[Most];  /* this processor's program has nothing more to ask */
    long given;       /* NMIs the guest got */
    long merged;      /* NMIs that found another one in the latch */
    long taken;       /* NMIs of the guest alone that were counted as a kick */
    long late;        /* x2APIC mode: a kick arrives at any time after its sender went on */
    long wire;        /* kicks that have not arrived yet */
    long leaf;        /* the map lets the guest write the xAPIC page */
    long wtlb[Most];  /* this processor's TLB lets it as well */
    long stale;       /* a translation without the right is used on after the page was opened */
    long quick;       /* another exit comes right behind each store to the page */
    long line;        /* a processor that leaves has a window in an output before it closes the page */
    long owner;       /* index + 1 of the processor that says why the machine ends, and resets it */
    long told;        /* how often it has said something, the reset among it */
} World;
static World w;
_Static_assert(sizeof(World)%8==0,"hashed in whole words");
static void *driver, *fiber[Most];
static void (*program[Most])(void);
static int exploring, abandon, who, here, begun[Most], ended[Most], blocked[Most], news[Most];
static uint64_t image[Most]; /* registers and stack at the last turn; 0 before the first */
static uint8_t *base[Most];
static jmp_buf home[Most];

static uint64_t mix(uint64_t h, const void *from, size_t bytes)
{
    const uint64_t *p=from;
    for (size_t i=0;i<bytes/8;++i) { h=(h^p[i])*UINT64_C(0x9e3779b97f4a7c15); h^=h>>32; }
    return h;
}
/** Give the turn back. What the fiber will do next depends on its registers that survive a
 * call and on its stack; the 32 bytes at RSP belong to the functions called here. */
static __declspec(noinline) void turn(void)
{
    static CONTEXT x;
    RtlCaptureContext(&x);
    uint64_t h=mix(1,&x.Rbx,5*8); /* RBX, RSP, RBP, RSI, RDI */
    h=mix(h,&x.R12,4*8);
    h=mix(h,&x.Xmm6,10*16);
    image[who]=mix(h,(const void *)(x.Rsp+32),(size_t)(base[who]-(uint8_t *)x.Rsp-32));
    SwitchToFiber(driver);
    if (abandon) longjmp(home[who],1);
}
static void step(void) { if (exploring) turn(); }
/* A wait: poll_begin(), look, poll_wait(). It goes on once another processor has changed
 * something since poll_begin(). */
static void poll_begin(void) { news[who]=0; }
static void poll_wait(void) { blocked[who]=1; turn(); }

/** What an earlier run left on the stack would make equal states look different. */
static __declspec(noinline) void wipe(void) { uint8_t old[3072]; __stosb(old,0,sizeof old); }

static void __stdcall body(void *arg)
{
    const int i=(int)(intptr_t)arg;
    base[i]=_AddressOfReturnAddress();
    for (;;) {
        if (!_setjmp(home[i])) {
            ((_JUMP_BUFFER *)home[i])->Frame=0; /* nothing to unwind on the way back */
            wipe();
            program[i]();
            ended[i]=1;
        }
        SwitchToFiber(driver);
    }
}

static uint64_t seen[Slots];
static unsigned long states_seen;
/** @return 1 if the driver has not been here before. */
static int is_new(uint64_t key)
{
    size_t at=(size_t)(key>>40)&(Slots-1);
    for (;seen[at];at=(at+1)&(Slots-1)) if (seen[at]==key) return 0;
    seen[at]=key;
    CHECK(++states_seen<Slots/2 && "room for the states");
    return 1;
}
static uint64_t state_key(void)
{
    uint64_t h=mix(2,&w,sizeof w);
    for (int i=0;i<Most;++i) {
        const uint64_t own[2]={image[i],(uint64_t)(begun[i]|ended[i]<<1|blocked[i]<<2|news[i]<<3)};
        h=mix(mix(h,vmcb[i],0x100),own,sizeof own);
    }
    return h|1;
}

static void explore(const char *name, const World *from, int count,
                    void (*a)(void), void (*b)(void), void (*c)(void), void (*after)(void))
{
    static World before;
    static uint64_t way[Deep];
    static uint8_t pick[Deep], choices[Deep];
    int known=0, longest=0;
    unsigned long long ends=0;
    scene=name;
    here=count;
    states_seen=0;
    memset(seen,0,sizeof seen);
    program[0]=a; program[1]=b; program[2]=c;
    for (;;) {
        int at=0, open;
        w=*from;
        for (int i=0;i<Most;++i) {
            memset(vmcb[i],0,0x100);
            image[i]=0;
            begun[i]=blocked[i]=news[i]=0;
            ended[i]=i>=count;
        }
        exploring=1;
        for (;;) {
            int able[Most], n=0;
            open=0;
            for (int i=0;i<count;++i) if (!ended[i]) { ++open; if (!blocked[i] || news[i]) able[n++]=i; }
            if (!open) break;
            CHECK(n && "somebody can go on");
            CHECK(at<Deep);
            if (at==known) {
                const uint64_t key=state_key();
                if (!is_new(key)) {
                    for (int k=0;k<at;++k) CHECK(way[k]!=key && "the waits end");
                    break;
                }
                way[at]=key; pick[at]=0; choices[at]=(uint8_t)n; ++known;
            }
            who=able[pick[at++]];
            before=w;
            blocked[who]=0;
            begun[who]=1;
            SwitchToFiber(fiber[who]);
            if (memcmp(&before,&w,sizeof w)) for (int i=0;i<count;++i) if (i!=who) news[i]=1;
        }
        exploring=0;
        if (at>longest) longest=at;
        if (!open) { after(); ++ends; }
        abandon=1;
        for (int i=0;i<count;++i) if (begun[i] && !ended[i]) { who=i; SwitchToFiber(fiber[i]); }
        abandon=0;
        while (known && pick[known-1]+1==choices[known-1]) --known;
        if (!known) break;
        ++pick[known-1];
    }
    CHECK(ends);
    printf("ip_smp: %s: %lu states, %llu ways to the end, at most %d steps\n",name,states_seen,ends,longest);
}

/* ---- the machine around the functions ---- */
static void kick_arrives(int i)
{
    CHECK(!w.init[i]);
    CHECK(!(w.latch[i]&1) || w.taken); /* two kicks only behind one of the guest's */
    if (w.latch[i]) ++w.merged;
    w.latch[i]|=1;
}
/** @return 1: a kick is out. */
static int kick(int i)
{
    if (!ip_smp_kick(&w.c[i])) return 0;
    step();
    if (w.late) ++w.wire;
    else kick_arrives(i);
    ip_smp_send_end(&w.c[i]);
    return 1;
}
/** An INIT that processor 0 has not sent. */
static void guest_init_out(int i)
{
    step();
    CHECK(!w.real[i] && !w.init[i]);
    w.sx[i]=1;
}
static void guest_nmi_out(int i)
{
    step();
    CHECK(!w.init[i]);
    if (w.latch[i]) ++w.merged;
    w.latch[i]|=2;
}

/** A moment with GIF = 1 in the host: the NMI gate. */
static void window(int i)
{
    step();
    if (!w.latch[i]) return;
    const int guests=w.latch[i]==2;
    w.latch[i]=0;
    if (!ip_smp_nmi_ours(&w.c[i])) w.c[i].waiting=1;
    else if (guests) ++w.taken;
}
/** One try to enter. @return 0: held. */
static int enter(int i)
{
    long epoch;
    const IpSmpEnter e=ip_smp_enter(&w.b,&w.c[i],&epoch);
    if (e==IpSmpEnterHeld) return 0;
    vmcb[i][0x5c]=e==IpSmpEnterFlush;
    CHECK(!ip_smp_entry_gate(&w.c[i],vmcb[i],epoch));
    step();
    if (vmcb[i][0x5c]) w.tlb[i]=w.map;
    w.guest[i]=1;
    CHECK(w.tlb[i]==w.map);
    return 1;
}
static void enter_wait(int i) { for (;;) { poll_begin(); if (enter(i)) return; window(i); poll_wait(); } }
/** In the guest until an NMI or an INIT is there, or all the others are at their end. */
static void stay(int i, int count)
{
    for (;;) {
        int others=0;
        poll_begin();
        step();
        CHECK(w.tlb[i]==w.map);
        for (int k=0;k<count;++k) others+=k!=i && w.over[k];
        if (w.latch[i] || w.sx[i]) return;
        if (others==count-1) {
            CHECK(!w.c[i].noted); /* nobody is left to take it out of the guest for it */
            return;
        }
        poll_wait();
    }
}
static void leave(int i) { step(); w.guest[i]=0; ip_smp_left(&w.c[i]); }
/** As ip_leave(). It asks once more behind its own window before it waits for the others. */
static void drain(int i)
{
    for (;;) {
        poll_begin();
        if (ip_smp_calm(&w.c[i])) break;
        window(i);
        if (ip_smp_calm(&w.c[i])) break;
        poll_wait();
    }
    window(i);
}
static void over(int i) { step(); w.over[i]=1; }

/* ---- a change of the map against an entry ---- */
static void change_target(void)
{
    for (int n=0;n<2;++n) { enter_wait(0); stay(0,2); leave(0); window(0); }
    drain(0);
}
static void maker(int me)
{
    for (;;) { poll_begin(); if (ip_smp_lock(&w.b,(uint32_t)me)) break; poll_wait(); }
    ip_smp_close(&w.b);
    for (;;) {
        poll_begin();
        const uint32_t i=ip_smp_inside(w.c,2);
        if (i==2) break;
        kick((int)i);
        poll_wait();
    }
    step();
    CHECK(!w.guest[0]);
    ++w.map;
    ip_smp_open(&w.b,1);
    ip_smp_unlock(&w.b);
    over(me);
}
static void change_maker(void) { maker(1); }
static void change_after(void)
{
    CHECK(!w.b.lock && !w.b.closed && w.b.epoch==1);
    CHECK(!w.latch[0] && !w.c[0].pending && !w.c[0].inside);
    CHECK(!w.c[0].waiting); /* no kick was taken for the guest's */
}

/* ---- two that want the same processor out ---- */
static void kicked_target(void)
{
    stay(0,3); leave(0); window(0);
    enter_wait(0); stay(0,3); leave(0); window(0);
    drain(0);
}
static void kicker(int me)
{
    for (;;) {
        poll_begin();
        step();
        if (!w.c[0].inside) break;
        kick(0);
        poll_wait();
    }
    over(me);
}
static void kicker1(void) { kicker(1); }
static void kicker2(void) { kicker(2); }
static void kicked_after(void) { CHECK(!w.latch[0] && !w.c[0].pending && !w.c[0].waiting); }

/* ---- one NMI for the guest beside kicks: it gets that one, unless the latch merged it ---- */
static void given_target(void)
{
    for (;;) {
        stay(0,3);
        leave(0);
        window(0);
        step();
        if (w.over[1] && w.over[2] && !w.latch[0] && !w.c[0].noted && !w.c[0].waiting) return;
        enter_wait(0);
        ip_smp_nmi_entry(&w.c[0],vmcb[0]);
        if (get(0x0a8)) { ++w.given; put(0x0a8,0); w.c[0].masked=0; }
    }
}
static void given_sender(void) { guest_nmi_out(0); over(1); }
static void given_maker(void) { maker(2); }
/** As ip_leave() asks for processor 0: until a kick is out or it is outside. */
static void given_kicker(int me)
{
    for (;;) {
        poll_begin();
        step();
        if (!w.c[0].inside || kick(0)) break;
        poll_wait();
    }
    over(me);
}
static void given_kicker1(void) { guest_nmi_out(0); given_kicker(1); }
static void given_kicker2(void) { given_kicker(2); }
static void given_after(void) { CHECK(w.given+w.merged==1 && !w.c[0].pending && !w.c[0].sending); }

/* ---- an NMI of the guest against the first entry of its target ---- */
static void guest_nmi_to(int target)
{
    for (;;) {
        ip_smp_send_begin(&w.c[target]);
        step();
        const IpSmpAct act=ip_smp_judge(IpSmpNmi,(IpSmpState)w.c[target].state,0,w.late!=0);
        int done=1;
        CHECK(act==IpSmpSend || act==IpSmpNote || act==IpSmpGive);
        if (act==IpSmpSend) guest_nmi_out(target);
        if (act==IpSmpNote) done=ip_smp_note(&w.c[target]);
        ip_smp_send_end(&w.c[target]);
        if (act==IpSmpGive) {
            ip_smp_give(&w.c[target]);
            for (;;) { poll_begin(); if (ip_smp_given(&w.c[target]) || kick(target)) break; poll_wait(); }
        }
        if (done) return;
    }
}
static void message_sender(void) { guest_nmi_to(0); over(1); }
static void message_after(void) { CHECK(w.given==1 && !w.c[0].pending && !w.c[0].sending); }
static void first_entry_target(void)
{
    CHECK(ip_smp_move(&w.c[0],IpSmpStarting,IpSmpGuest));
    for (;;) {
        enter_wait(0);
        ip_smp_nmi_entry(&w.c[0],vmcb[0]);
        if (get(0x0a8)) { ++w.given; put(0x0a8,0); }
        stay(0,2);
        leave(0);
        window(0);
        step();
        if (w.over[1] && !w.latch[0] && !w.c[0].noted && !w.c[0].waiting) return;
    }
}
static void first_entry_sender(void) { guest_nmi_to(0); over(1); }
static void first_entry_after(void) { CHECK(w.given==1 && !w.c[0].sending); }

/* ---- an NMI of the guest against an INIT that is a real one ---- */
static void init_sender(void)
{
    CHECK(ip_smp_init_step(&w.c[2],IpSmpForeign));
    for (;;) { poll_begin(); step(); if (!w.c[2].sending) break; poll_wait(); }
    step();
    w.init[2]=1;
}
static void init_nmi_sender(void) { guest_nmi_to(2); }
static void init_after(void) { CHECK((w.latch[2]!=0)+w.c[2].noted==1 && !w.c[2].sending); }

/* ---- a map change against a processor on its way to the INIT state ---- */
static void leaving_target(void)
{
    for (;;) {
        stay(0,3);
        leave(0);
        window(0);
        step();
        if (w.sx[0]) break; /* only the #SX makes it leave for good, a kick does not */
        enter_wait(0);
    }
    (void)ip_smp_init_step(&w.c[0],IpSmpGuest);
    drain(0);
    CHECK(ip_smp_get_ready(&w.b,&w.c[0]));
    for (;;) { poll_begin(); step(); if (w.init[0]) return; poll_wait(); }
}
/** From the redirected INIT to the moment before the next STARTUP goes out. */
static void leaving_init(void)
{
    step();
    w.sx[0]=1;
    for (;;) { poll_begin(); if (ip_smp_find(w.c,1,IpSmpReady)==0) break; poll_wait(); }
    CHECK(ip_smp_begin_reset(&w.b,&w.c[0]));
    step();
    CHECK(!w.latch[0] && !w.wire); /* it would be held in the INIT state */
    w.init[0]=1;
    CHECK(ip_smp_move(&w.c[0],IpSmpReset,IpSmpInited) && ip_smp_move(&w.c[0],IpSmpInited,IpSmpStarting));
    for (;;) { poll_begin(); step(); if (!w.c[0].sending) break; poll_wait(); }
    ip_smp_fresh(&w.c[0]);
    over(1);
}
static void leaving_first(void) { CHECK(ip_smp_init_step(&w.c[0],IpSmpGuest)); leaving_init(); }
static void leaving_maker(void) { maker(2); }
static void leaving_kicker(void) { given_kicker(2); }
/** No NMI of the old code is left for the next start. */
static void leaving_after(void)
{
    CHECK(!w.c[0].pending && !w.c[0].sending && !w.c[0].waiting && !w.latch[0] && !w.wire);
    CHECK(!w.c[0].noted);
}
/* The same behind an NMI: a raw one, which can be taken for the kick, and one of a message. */
static void leaving_raw_first(void) { guest_nmi_out(0); leaving_first(); }
static void leaving_nmi_first(void) { guest_nmi_to(0); leaving_first(); }
/** The INIT comes from a device: no sender has made the step of the state. */
static void leaving_device_first(void) { guest_nmi_to(0); leaving_init(); }
/** An NMI with a logical destination, as ip_logical_nmi() sends it, or the stop instead. */
static void logical_sender(void)
{
    ip_smp_send_begin(&w.c[0]);
    if (ip_smp_raw_nmi(&w.c[0])) guest_nmi_out(0);
    ip_smp_send_end(&w.c[0]);
    over(2);
}
/** An INIT of the guest, as ip_message_to() sends it to a processor that is not foreign. */
static void guest_init_to(int target)
{
    for (;;) {
        ip_smp_send_begin(&w.c[target]);
        step();
        const IpSmpState s=(IpSmpState)w.c[target].state;
        const IpSmpAct act=ip_smp_judge(IpSmpInit,s,0,0);
        CHECK(act==IpSmpDrop || s==IpSmpGuest);
        const int inside=act==IpSmpSend && ip_smp_send_inside(IpSmpInit,s);
        if (!inside) ip_smp_send_end(&w.c[target]);
        const int goes=act==IpSmpSend && ip_smp_init_step(&w.c[target],s);
        if (goes) guest_init_out(target);
        if (inside) ip_smp_send_end(&w.c[target]);
        if (goes || act==IpSmpDrop) return;
    }
}
static void init_message_sender(void) { guest_init_to(0); over(1); }
/** As ip_leave() to its end. The INIT of a device has arrived before the first step; one that
 * a device sends behind R_INIT = 0 is a real one, and nothing here can hold it back. */
static void init_leaving_target(void)
{
    leave(0);
    w.sx[0]=0;
    (void)ip_smp_init_step(&w.c[0],IpSmpGuest);
    drain(0);
    w.sx[0]=0; /* the last window takes another one as well */
    step();
    CHECK(!w.sx[0]); /* held with GIF = 0, it would be a real one from here on */
    w.real[0]=1;
    CHECK(ip_smp_get_ready(&w.b,&w.c[0]));
}
static void init_message_after(void) { CHECK(w.real[0] && !w.c[0].sending && w.c[0].state==IpSmpReady); }
/** What carries the kicks when `late` is set. */
static void carrier(void)
{
    for (;;) {
        poll_begin();
        step();
        if (w.wire) { --w.wire; kick_arrives(0); continue; }
        if (w.over[1]) return;
        poll_wait();
    }
}

/* ---- a stop against an INIT for processor 0 ---- */
/** A line of the end, or the reset: both by one processor alone. */
static void ends(int i)
{
    step();
    CHECK(!w.owner || w.owner==i+1);
    w.owner=i+1;
    ++w.told;
}
/** As ip_others_stop() with two processors. @return 0: another one stops the machine, this one halts. */
static int others_stop(int i)
{
    const IpSmpStop claim=ip_smp_stop(&w.b,(uint32_t)i);
    if (claim==IpSmpStopOther) { ip_smp_stopped(&w.c[i]); return 0; }
    if (claim==IpSmpStopFirst) guest_init_out(!i);
    return 1;
}
/** Processor 0: an exit with the look at `stop`, a window in an output, the entry. An INIT that it
 * takes in the window leads to ip_restart(), whoever has sent it. The look in ip_leave() is left
 * out: a stop can also begin behind it. */
static void stop_first(void)
{
    for (;;) {
        leave(0);
        step();
        if (w.b.stop) break;
        window(0);
        if (w.sx[0]) {
            w.sx[0]=0;
            (void)ip_smp_init_step(&w.c[0],IpSmpGuest);
            if (others_stop(0)) { ends(0); ends(0); }
            return;
        }
        if (!enter(0)) break; /* held: by the stop alone, and ip_breath() halts */
        for (;;) {
            poll_begin();
            step();
            if (w.sx[0]) break;
            poll_wait();
        }
    }
    CHECK(w.b.stop);
    ip_smp_stopped(&w.c[0]);
}
static void stop_maker(void) { if (others_stop(1)) { ends(1); ends(1); } }
static void stop_device(void) { guest_init_out(0); }
static void stop_after(void) { CHECK(w.owner==w.b.stop && w.told==2 && w.c[2-w.owner].state==IpSmpStopped); }

/* ---- the xAPIC page, open and closed ---- */
/** A message that the guest has sent without an exit. A STARTUP does nothing to a processor
 * that is not in the INIT state; behind R_INIT = 0 it would start the guest's code outside. */
static void raw_arrives(int t, IpSmpKind kind)
{
    CHECK(!w.real[t] && !w.init[t]);
    if (kind==IpSmpInit) w.sx[t]=1;
    if (kind==IpSmpNmi) { if (w.latch[t]) ++w.merged; w.latch[t]|=2; }
}
/** As ip_breath(). @return 1: an INIT was taken. */
static int page_window(int i)
{
    const long asked=ip_smp_asked(&w.c[i]);
    window(i);
    const int init=w.sx[i]!=0;
    if (init) { w.sx[i]=0; (void)ip_smp_init_step(&w.c[i],IpSmpGuest); }
    ip_smp_answer(&w.c[i],asked);
    return init;
}
/** As ip_enter(). @return 1: an INIT was taken while the gate was closed. */
static int page_enter(int i)
{
    for (;;) {
        poll_begin();
        if (enter(i)) { if (vmcb[i][0x5c]) w.wtlb[i]=0; return 0; }
        if (page_window(i)) return 1;
        poll_wait();
    }
}
/** The same message by an exit, as ip_message_to(). The sender has sent its INIT before, so a
 * STARTUP that finds the target in the guest is one that nobody would ever hear of. */
static void page_exit_message(int t, IpSmpKind kind)
{
    if (kind==IpSmpInit) guest_init_to(t);
    else if (kind==IpSmpNmi) guest_nmi_to(t);
    else { step(); CHECK(w.c[t].state!=IpSmpGuest || w.leaf); }
}
/** One store to ICR low in the guest. */
static void page_store(int i, int t, IpSmpKind kind)
{
    for (;;) {
        step();
        if (w.latch[i]) { leave(i); (void)page_window(i); (void)page_enter(i); continue; }
        if (!w.wtlb[i] && (!w.leaf || w.stale)) {
            leave(i);
            page_exit_message(t,kind);
            break;
        }
        CHECK(w.leaf); /* no old translation outlives the closing */
        w.wtlb[i]=1;
        step(); /* the APIC has it, and it is on its way */
        if (!w.latch[i] && !w.quick) { raw_arrives(t,kind); return; }
        if (ip_smp_page_open(&w.b)) { raw_arrives(t,kind); leave(i); break; } /* waits for the ICR */
        leave(i);
        (void)page_window(i);
        step(); /* nobody has waited: it arrives behind the window that a closer asks for */
        raw_arrives(t,kind);
        break;
    }
    (void)page_window(i);
    (void)page_enter(i);
}
static void page_take(int i)
{
    for (;;) { poll_begin(); if (ip_smp_lock(&w.b,(uint32_t)i)) return; (void)page_window(i); poll_wait(); }
}
static void page_all_out(void)
{
    ip_smp_close(&w.b);
    for (;;) {
        poll_begin();
        uint32_t k=ip_smp_inside(w.c,(uint32_t)here);
        if (k==(uint32_t)here) break;
        for (;k<(uint32_t)here;++k) (void)kick((int)k);
        poll_wait();
    }
    step();
    for (int k=0;k<here;++k) CHECK(!w.guest[k]);
}
static void page_close(int i)
{
    page_take(i);
    if (ip_smp_page_open(&w.b)) {
        page_all_out();
        for (int k=0;k<here;++k) if (k!=i) ip_smp_ask(&w.c[k]);
        for (int k=0;k<here;++k) if (k!=i) for (;;) {
            poll_begin();
            if (ip_smp_answered(&w.c[k])) break;
            step();
            if (w.over[k]) break; /* its program is at its end, and would answer */
            poll_wait();
        }
        step();
        w.leaf=0;
        ip_smp_page(&w.b,0);
        ++w.map;
        ip_smp_open(&w.b,1);
    }
    ip_smp_unlock(&w.b);
}
/** In the guest until an INIT comes, then as ip_leave(). */
static void page_leaver(int i)
{
    IpSmpCpu *c=&w.c[i];
    for (;;) {
        for (;;) { poll_begin(); step(); if (w.sx[i] || w.latch[i]) break; poll_wait(); }
        const int init=w.sx[i]!=0;
        w.sx[i]=0;
        leave(i);
        if (init || page_window(i) || page_enter(i)) break;
    }
    (void)ip_smp_init_step(c,IpSmpGuest);
    if (w.line) (void)page_window(i); /* the output of IpExit() */
    page_close(i);
    for (;;) {
        poll_begin();
        if (ip_smp_calm(c)) break;
        (void)page_window(i);
        if (ip_smp_calm(c)) break;
        poll_wait();
    }
    (void)page_window(i);
    step();
    CHECK(!w.sx[i] && !w.latch[i]); /* held, it would meet R_INIT = 0 */
    CHECK(!w.leaf && !ip_smp_page_open(&w.b));
    w.real[i]=1;
    CHECK(ip_smp_get_ready(&w.b,c));
    CHECK(!ip_smp_page_gate(&w.b,w.c,(uint32_t)here));
    over(i);
}
static void page_leaver0(void) { page_leaver(0); }
static void page_leaver2(void) { page_leaver(2); }
/** As ip_start_other() behind its step to IpSmpGuest. */
static void page_opener(void)
{
    page_take(2);
    if (ip_smp_all_guest(w.c,(uint32_t)here)) {
        ip_smp_page(&w.b,1);
        step();
        w.leaf=1;
        for (int k=0;k<here;++k) CHECK(!w.real[k]);
        CHECK(!ip_smp_page_gate(&w.b,w.c,(uint32_t)here));
    }
    ip_smp_unlock(&w.b);
    over(2);
}
static void page_maker(void)
{
    page_take(2);
    page_all_out();
    ++w.map;
    ip_smp_open(&w.b,1);
    ip_smp_unlock(&w.b);
    over(2);
}
static void page_sender_end(void) { leave(1); over(1); }
static void page_sender(void) { page_store(1,0,IpSmpInit); page_store(1,0,IpSmpStartup); page_sender_end(); }
static void page_nmi_sender(void) { page_store(1,0,IpSmpNmi); page_sender(); }
/** An INIT to two, then the STARTUP of one: the other may have closed the page before this one
 * has taken its INIT. */
static void page_sender_two(int started)
{
    page_store(1,0,IpSmpInit); page_store(1,2,IpSmpInit);
    page_store(1,started,IpSmpStartup);
    page_sender_end();
}
static void page_sender_two0(void) { page_sender_two(0); }
static void page_sender_two2(void) { page_sender_two(2); }
static void page_after(void)
{
    CHECK(!w.b.open && !w.leaf && !w.b.lock && !w.b.closed);
    CHECK(w.real[0] && w.c[0].state==IpSmpReady);
}
static void page_two_after(void) { page_after(); CHECK(w.real[2] && w.c[2].state==IpSmpReady); }

/* ---- ready processors against the entry of processor 0 ---- */
/** At no moment are fewer counted than are in IpSmpReady. */
static void ready_counted(int count)
{
    long in=0;
    for (int i=0;i<count;++i) in+=w.c[i].state==IpSmpReady;
    CHECK(w.b.ready>=in);
}
/** As ip_enter() and ip_serve(), until `count` - 1 processors have had their step. One that
 * it misses leaves it in the guest with nobody to take it out, and the driver fails. */
static void ready_first(int count)
{
    for (int served=0;served<count-1;) {
        enter_wait(0);
        step();
        ready_counted(count);
        if (!w.b.ready || ip_smp_find(w.c,(uint32_t)count,IpSmpReady)==(uint32_t)count) {
            stay(0,count);
            leave(0);
            window(0);
            continue;
        }
        leave(0);
        for (uint32_t t;(t=ip_smp_find(w.c,(uint32_t)count,IpSmpReady))!=(uint32_t)count;++served)
            CHECK(ip_smp_begin_reset(&w.b,&w.c[t]));
        window(0);
    }
    drain(0);
}
static void ready_first1(void) { ready_first(2); }
static void ready_first2(void) { ready_first(3); }
/** As the end of ip_leave(). */
static void ready_target(int me)
{
    CHECK(ip_smp_get_ready(&w.b,&w.c[me]));
    for (;;) {
        poll_begin();
        step();
        if (!w.c[0].inside || kick(0)) break;
        poll_wait();
    }
}
static void ready_target1(void) { ready_target(1); }
static void ready_target2(void) { ready_target(2); }
static void ready_after(void) { CHECK(!w.latch[0] && !w.c[0].pending && !w.c[0].waiting && !w.b.ready); }

static void orders(void)
{
    static World from;
    driver=ConvertThreadToFiber(0);
    CHECK(driver);
    for (int i=0;i<Most;++i) { fiber[i]=CreateFiber(0,body,(void *)(intptr_t)i); CHECK(fiber[i]); }

    memset(&from,0,sizeof from);
    from.c[0].state=IpSmpGuest;
    explore("map change against entry",&from,2,change_target,change_maker,0,change_after);

    from.c[0].inside=from.guest[0]=1;
    explore("two kickers",&from,3,kicked_target,kicker1,kicker2,kicked_after);
    explore("one NMI beside a map change",&from,3,given_target,given_sender,given_maker,given_after);
    explore("one NMI beside two kickers",&from,3,given_target,given_kicker1,given_kicker2,given_after);
    explore("map change against leaving",&from,3,leaving_target,leaving_first,leaving_maker,leaving_after);
    explore("map change and raw NMI against leaving",&from,3,leaving_target,leaving_raw_first,leaving_maker,leaving_after);
    explore("kicker and raw NMI against leaving",&from,3,leaving_target,leaving_raw_first,leaving_kicker,leaving_after);
    explore("map change and NMI message against leaving",&from,3,leaving_target,leaving_nmi_first,leaving_maker,leaving_after);
    explore("NMI message, then the INIT of a device",&from,2,leaving_target,leaving_device_first,0,leaving_after);
    explore("NMI message beside a map change",&from,3,given_target,message_sender,given_maker,message_after);
    explore("logical NMI against leaving",&from,3,leaving_target,leaving_first,logical_sender,leaving_after);
    from.sx[0]=1;
    explore("INIT message against the INIT of a device",&from,2,init_leaving_target,init_message_sender,0,init_message_after);
    from.sx[0]=0;
    explore("a stop against the INIT of a device for processor 0",&from,3,stop_first,stop_maker,stop_device,stop_after);
    from.late=1;
    explore("x2APIC: NMI message against leaving",&from,3,leaving_target,leaving_nmi_first,carrier,leaving_after);
    from.late=0;

    memset(&from,0,sizeof from);
    for (int i=0;i<Most;++i) from.c[i].state=IpSmpGuest;
    for (int i=0;i<2;++i) from.c[i].inside=from.guest[i]=1;
    explore("the page is opened against INIT and STARTUP",&from,3,page_leaver0,page_sender,page_opener,page_after);
    from.stale=1;
    explore("the same with old translations",&from,3,page_leaver0,page_sender,page_opener,page_after);
    from.stale=0;
    from.quick=1;
    explore("the same with an exit behind each store",&from,3,page_leaver0,page_sender,page_opener,page_after);
    from.quick=0;
    from.b.open=from.leaf=1;
    explore("open page: NMI, INIT and STARTUP",&from,2,page_leaver0,page_nmi_sender,0,page_after);
    explore("open page: INIT and STARTUP beside a map change",&from,3,page_leaver0,page_sender,page_maker,page_after);
    from.c[2].inside=from.guest[2]=1;
    explore("open page: INIT to two, STARTUP to the first",&from,3,page_leaver0,page_sender_two0,page_leaver2,page_two_after);
    explore("open page: INIT to two, STARTUP to the second",&from,3,page_leaver0,page_sender_two2,page_leaver2,page_two_after);
    from.line=1;
    explore("the same with a line before each closing",&from,3,page_leaver0,page_sender_two2,page_leaver2,page_two_after);

    memset(&from,0,sizeof from);
    from.c[0].state=IpSmpStarting;
    explore("NMI against first entry",&from,2,first_entry_target,first_entry_sender,0,first_entry_after);

    memset(&from,0,sizeof from);
    explore("NMI against real INIT",&from,2,init_nmi_sender,init_sender,0,init_after);

    from.c[0].state=IpSmpGuest;
    from.c[1].state=IpSmpLeaving;
    explore("ready against processor 0",&from,2,ready_first1,ready_target1,0,ready_after);
    from.c[2].state=IpSmpLeaving;
    explore("two ready against processor 0",&from,3,ready_first2,ready_target1,ready_target2,ready_after);
    scene="tables";
}

/* ---- tables ---- */
static void states(void)
{
    /* foreign, inited, starting, guest, leaving, ready, reset, stopped */
    static const char *const step_to[8]={"1","2","3","4","5","6","1",""};
    for (int from=0;from<8;++from) for (int to=0;to<8;++to) for (int is=0;is<8;++is) {
        IpSmpCpu c={0};
        const int may=strchr(step_to[from],'0'+to)!=0 && to;
        c.state=is;
        CHECK(ip_smp_move(&c,(IpSmpState)from,(IpSmpState)to)==(may && is==from));
        CHECK(c.state==(may && is==from ? to : is));
    }
    IpSmpCpu c={0};
    c.state=3;
    ip_smp_stopped(&c);
    CHECK(c.state==7);
    CHECK(ip_smp_after_init(IpSmpGuest)==IpSmpLeaving && ip_smp_after_init(IpSmpForeign)==IpSmpInited);
    for (int is=0;is<8;++is) {
        /* Counted only with the step: 4 is leaving, 5 ready, 6 reset. */
        IpSmpBoard b={0};
        b.ready=1; c.state=is;
        CHECK(ip_smp_get_ready(&b,&c)==(is==4) && c.state==(is==4 ? 5 : is) && b.ready==1+(is==4));
        b.ready=1; c.state=is;
        CHECK(ip_smp_begin_reset(&b,&c)==(is==5) && c.state==(is==5 ? 6 : is) && b.ready==1-(is==5));
        c.state=is;
        CHECK(ip_smp_raw_nmi(&c)==(is==0 || is==3));
        /* An NMI that waits ends with the code it was for, and stays for a first start. */
        for (int from=0;from<=3;from+=3) {
            c.state=is; c.noted=1;
            CHECK(ip_smp_init_step(&c,(IpSmpState)from)==(is==from));
            CHECK(c.state==(is==from ? (from ? 4 : 1) : is) && c.noted==!(is==from && from));
        }
    }
}

static void messages(void)
{
    static const char letter[]="SDTGNWRK"; /* send, drop, tell, start, note, wait, restart, give */
    static const char *const want[3]={"SDWSDDDD","TGDDWWWD","SNNKNNND"};
    for (int x2=0;x2<2;++x2) for (int kind=0;kind<3;++kind) for (int s=0;s<8;++s) {
        /* x2APIC mode: nobody knows when an NMI has arrived at a foreign processor */
        const char act=x2 && kind==2 && s==0 ? 'T' : want[kind][s];
        CHECK(letter[ip_smp_judge((IpSmpKind)kind,(IpSmpState)s,0,x2)]==act);
        CHECK(letter[ip_smp_judge((IpSmpKind)kind,(IpSmpState)s,1,x2)]==(kind==0 && s!=7 ? 'R' : act));
    }

    enum { No, Yes, Maybe };
    static const struct { int line; uint32_t low, dest; int x2; uint32_t self, id; int kind, hit; const char *name; } row[]={
        /* physical: the ID alone; all ones is everybody */
        {__LINE__,0x4500,3,0,0,3,IpSmpInit,Yes,0}, {__LINE__,0x4500,3,0,0,2,IpSmpInit,No,0},
        {__LINE__,0x0601,3,0,0,3,IpSmpStartup,Yes,0}, {__LINE__,0x4601,3,0,0,3,IpSmpStartup,Yes,0},
        {__LINE__,0x4400,3,0,0,3,IpSmpNmi,Yes,0}, {__LINE__,0x4400,0xff,0,0,3,IpSmpNmi,Yes,0},
        {__LINE__,0x4400,0xff,1,0,3,IpSmpNmi,No,0}, {__LINE__,0x4400,UINT32_MAX,1,0,3,IpSmpNmi,Yes,0},
        {__LINE__,0x4400,0x103,1,0,3,IpSmpNmi,No,0}, {__LINE__,0x4400,0x103,1,0,0x103,IpSmpNmi,Yes,0},
        /* shorthands: self, all, all but self; the destination does not count */
        {__LINE__,0x44400,9,0,2,2,IpSmpNmi,Yes,0}, {__LINE__,0x44400,9,0,2,9,IpSmpNmi,No,0},
        {__LINE__,0x84400,9,0,2,2,IpSmpNmi,Yes,0}, {__LINE__,0x84400,9,0,2,3,IpSmpNmi,Yes,0},
        {__LINE__,0xc4500,9,0,2,2,IpSmpInit,No,0}, {__LINE__,0xc4500,9,0,2,3,IpSmpInit,Yes,0},
        {__LINE__,0xc4601,9,0,2,3,IpSmpStartup,Yes,0},
        /* with all or all but self the mode is ignored and physical is used */
        {__LINE__,0xc4d00,9,0,2,3,IpSmpInit,Yes,0}, {__LINE__,0xc4e01,9,0,2,3,IpSmpStartup,Yes,0},
        /* logical: xAPIC needs the LDR, x2APIC is cluster and bit */
        {__LINE__,0x4c00,1,0,0,0,IpSmpNmi,Maybe,0}, {__LINE__,0x4c00,0xff,0,0,5,IpSmpNmi,Yes,0},
        {__LINE__,0x4c00,0x00000008,1,0,3,IpSmpNmi,Yes,0}, {__LINE__,0x4c00,0x00000008,1,0,2,IpSmpNmi,No,0},
        {__LINE__,0x4c00,0x00010008,1,0,0x13,IpSmpNmi,Yes,0}, {__LINE__,0x4c00,0x00010008,1,0,3,IpSmpNmi,No,0},
        {__LINE__,0x4c00,UINT32_MAX,1,0,0x13,IpSmpNmi,Yes,0},
        /* refused */
        {__LINE__,0x4d00,2,0,0,1,IpSmpInit,Maybe,"LOGICAL INIT"}, {__LINE__,0x4e01,2,0,0,1,IpSmpStartup,Maybe,"LOGICAL STARTUP"},
        {__LINE__,0x4500,2,0,2,2,IpSmpInit,Yes,"INIT TO ITSELF"}, {__LINE__,0x4500,0xff,0,2,1,IpSmpInit,Yes,"INIT TO ITSELF"},
        {__LINE__,0x44500,1,0,2,2,IpSmpInit,Yes,"INIT TO ITSELF"}, {__LINE__,0x84500,1,0,2,1,IpSmpInit,Yes,"INIT TO ITSELF"},
        /* level: assert is an INIT, de-assert is none, to whomever it goes */
        {__LINE__,0xc500,3,0,0,3,IpSmpInit,Yes,0}, {__LINE__,0x8500,3,0,0,3,IpSmpOther,Yes,0},
        {__LINE__,0x88500,3,0,0,3,IpSmpOther,Yes,0}, {__LINE__,0x0500,3,0,0,3,IpSmpInit,Yes,0},
        /* the others: fixed, lowest priority, SMI */
        {__LINE__,0x4040,3,0,0,3,IpSmpOther,Yes,0}, {__LINE__,0x4140,3,0,0,3,IpSmpOther,Yes,0},
        {__LINE__,0x4200,3,0,0,3,IpSmpOther,Yes,0},
    };
    for (unsigned i=0;i<sizeof row/sizeof row[0];++i) {
        IpSmpMessage m;
        const char *name=ip_smp_parse(row[i].low,row[i].dest,row[i].x2,row[i].self,&m);
        const int right=(name && row[i].name) ? !strcmp(name,row[i].name) : name==row[i].name;
        if (!right || m.kind!=row[i].kind || m.low!=row[i].low || m.dest!=row[i].dest ||
            (int)ip_smp_addressed(&m,row[i].id,row[i].self)!=row[i].hit) {
            printf("line %d: failed: message %08X to %08X: %s, kind %d\n",row[i].line,row[i].low,row[i].dest,name?name:"taken",m.kind);
            exit(1);
        }
    }
}

static void board(void)
{
    IpSmpBoard b={0};
    IpSmpCpu c={0};
    long epoch=-1, last=0;
    uint32_t still=0;
    CHECK(ip_smp_lock(&b,0) && b.lock==1 && !ip_smp_lock(&b,1) && !ip_smp_lock(&b,0));
    ip_smp_unlock(&b);
    CHECK(ip_smp_lock(&b,1) && b.lock==2);
    ip_smp_close(&b);
    CHECK(ip_smp_enter(&b,&c,&epoch)==IpSmpEnterHeld && !c.inside);
    ip_smp_open(&b,0);
    CHECK(!b.closed && b.epoch==0 && ip_smp_enter(&b,&c,&epoch)==IpSmpEnterGo && c.inside==1 && epoch==0);
    ip_smp_left(&c);
    ip_smp_close(&b);
    ip_smp_open(&b,1);
    CHECK(b.epoch==1 && ip_smp_enter(&b,&c,&epoch)==IpSmpEnterFlush && epoch==1);
    vmcb[0][0x5c]=0;
    const char *stale=ip_smp_entry_gate(&c,vmcb[0],epoch);
    CHECK(stale && !strcmp(stale,"ENTRY STALE MAP") && c.seen==0);
    vmcb[0][0x5c]=1;
    CHECK(!ip_smp_entry_gate(&c,vmcb[0],epoch) && c.seen==1);
    vmcb[0][0x5c]=0;
    CHECK(!ip_smp_entry_gate(&c,vmcb[0],epoch));
    ip_smp_left(&c);
    /* A flush that no VMRUN followed is still owed. */
    b.epoch=2;
    CHECK(ip_smp_enter(&b,&c,&epoch)==IpSmpEnterFlush);
    ip_smp_left(&c);
    CHECK(ip_smp_enter(&b,&c,&epoch)==IpSmpEnterFlush);
    ip_smp_left(&c);
    /* The stop belongs to the first one, which may come back; nobody enters any more. */
    CHECK(ip_smp_stop(&b,2)==IpSmpStopFirst && b.stop==3);
    CHECK(ip_smp_stop(&b,2)==IpSmpStopOwn && ip_smp_stop(&b,0)==IpSmpStopOther && ip_smp_stop(&b,3)==IpSmpStopOther && b.stop==3);
    CHECK(ip_smp_enter(&b,&c,&epoch)==IpSmpEnterHeld && !c.inside);

    /* The real INIT is taken once the count stands still for three readings. */
    c.beat=5;
    CHECK(!ip_smp_taken(&c,&last,&still,3));
    CHECK(!ip_smp_taken(&c,&last,&still,3) && !ip_smp_taken(&c,&last,&still,3));
    c.beat=6;
    CHECK(!ip_smp_taken(&c,&last,&still,3));
    CHECK(!ip_smp_taken(&c,&last,&still,3) && !ip_smp_taken(&c,&last,&still,3) && ip_smp_taken(&c,&last,&still,3));
}

/* Who may write the xAPIC page: each state at each place, the others in the guest. The orders
 * below ask only as the opener and the leaver do, so never about every place and state. */
static void page(void)
{
    /* foreign, inited, starting, guest, leaving, ready, reset, stopped */
    static const char all[]="00010000", open[]="00011001";
    CHECK(sizeof all-1==IpSmpStates && sizeof open-1==IpSmpStates);
    for (unsigned at=0;at<Most;++at) for (long state=0;state<IpSmpStates;++state) {
        IpSmpBoard b={0};
        IpSmpCpu c[Most]={0};
        for (unsigned i=0;i<Most;++i) c[i].state=IpSmpGuest;
        c[at].state=state;
        CHECK(ip_smp_all_guest(c,Most)==all[state]-'0');
        CHECK(!ip_smp_page_gate(&b,c,Most));
        ip_smp_page(&b,1);
        const char *why=ip_smp_page_gate(&b,c,Most);
        CHECK(open[state]=='1' ? !why : why && !strcmp(why,"APIC PAGE OPEN"));
    }
}

/* 00Ch: intercepts, IRET is bit 20; 070h EXITCODE, 74h = IRET; 088h EXITINTINFO; 0A8h
 * EVENTINJ; 578h RIP. */
static void guest_nmi(void)
{
    const uint32_t kept=1u<<1|1u<<28|1u<<31;
    IpSmpCpu c={0};
    memset(vmcb[0],0,sizeof vmcb[0]);
    put(0x00c,kept);
    ip_smp_nmi_entry(&c,vmcb[0]);
    CHECK(!get(0x0a8) && (uint32_t)get(0x00c)==kept);

    /* Another event goes first, then the NMI, once. */
    c.waiting=1;
    put(0x0a8,0x80000b0d);
    ip_smp_nmi_entry(&c,vmcb[0]);
    CHECK(get(0x0a8)==0x80000b0d && c.waiting);
    put(0x0a8,0);
    ip_smp_nmi_entry(&c,vmcb[0]);
    CHECK((get(0x0a8)&~UINT64_C(0xff))==0x80000200 && !c.waiting && (uint32_t)get(0x00c)==(kept|1u<<20));

    /* A second one waits for the end of the handler: an exit in it, then the IRET, an exit
     * at the IRET that comes before it has executed, and one behind it. */
    put(0x0a8,0);
    c.noted=1;
    put(0x070,0x72); put(0x578,0x1000);
    ip_smp_nmi_exit(&c,vmcb[0]);
    ip_smp_nmi_entry(&c,vmcb[0]);
    CHECK(!get(0x0a8) && c.waiting && !c.noted);
    put(0x070,0x74); put(0x578,0x2000);
    ip_smp_nmi_exit(&c,vmcb[0]);
    CHECK((uint32_t)get(0x00c)==kept);
    ip_smp_nmi_entry(&c,vmcb[0]);
    CHECK(!get(0x0a8) && c.waiting);
    put(0x070,0x61);
    ip_smp_nmi_exit(&c,vmcb[0]);
    ip_smp_nmi_entry(&c,vmcb[0]);
    CHECK(!get(0x0a8) && c.waiting);
    put(0x578,0x2002);
    ip_smp_nmi_exit(&c,vmcb[0]);
    ip_smp_nmi_entry(&c,vmcb[0]);
    CHECK((get(0x0a8)&~UINT64_C(0xff))==0x80000200 && !c.waiting && (uint32_t)get(0x00c)==(kept|1u<<20));

    /* A new start forgets the handler and an NMI that was counted as a kick, but no message
     * and nothing else that others write. */
    for (long noted=0;noted<4;++noted) {
        c.waiting=c.masked=1; c.noted=noted; c.pending=c.sending=c.asked=1;
        ip_smp_fresh(&c);
        CHECK(!c.waiting && !c.masked && c.noted==(noted&1) && c.pending==1 && c.sending==1 && !c.asked);
        CHECK(!ip_smp_extra(&c) && ip_smp_extra(&c) && ip_smp_extra(&c)); /* anew behind each start */
    }
    /* A message that is taken back leaves the other one. */
    c.state=IpSmpGuest; c.noted=2;
    CHECK(!ip_smp_note(&c) && c.noted==2);
    c.state=IpSmpInited;
    CHECK(ip_smp_note(&c) && c.noted==3);
}

/** The next one behind a processor, round the end, and never one in another state. */
static void neighbours(void)
{
    scene="neighbours";
    memset(&w,0,sizeof w);
    for (int i=0;i<Most;++i) w.c[i].state=IpSmpGuest;
    CHECK(ip_smp_other(w.c,3,0,IpSmpGuest)==1 && ip_smp_other(w.c,3,2,IpSmpGuest)==0);
    w.c[1].state=IpSmpInited;
    CHECK(ip_smp_other(w.c,3,0,IpSmpGuest)==2 && ip_smp_other(w.c,2,0,IpSmpGuest)==0);
    w.c[2].state=IpSmpStopped;
    CHECK(ip_smp_other(w.c,3,0,IpSmpGuest)==0 && ip_smp_other(w.c,1,0,IpSmpGuest)==0);
}

int main(void)
{
    states();
    neighbours();
    messages();
    board();
    page();
    guest_nmi();
    orders();
    puts("ip_smp: tables, messages, gate, NMI and every order of the shared accesses");
    return 0;
}
