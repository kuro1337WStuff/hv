/* Host contract test for the CPUID-routed diagnostic wire v5.
 * No VM, SVM, media or privileged instruction. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
#include "../../firmware/stock_hypercall.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    StockHvStats s; memset(&s,0,sizeof(s)); s.exits=77;
    StockHvSession sess; memset(&sess,0,sizeof(sess));
    UINT64 rax=1, rcx=0, rdx=HV_WIRE_CLASS_DIAG, r8=HV_WIRE_VERSION,
           r10=HV_WIRE_SENTINEL, r11=0xABCDEF0123456789ull;
    /* Non-session-shaped CPUID is not consumed. */
    r10=0x1234;
    CHECK(!stock_wire_dispatch(&rax,&rcx,&rdx,&r8,&r10,&r11,0,&sess,&s,0));
    r10=HV_WIRE_SENTINEL; r11=0;
    CHECK(!stock_wire_dispatch(&rax,&rcx,&rdx,&r8,&r10,&r11,0,&sess,&s,0));
    /* Establish session: slot 12, seq 0, data 0, class DIAG, version 5. */
    r11=0xABCDEF0123456789ull;
    rcx=stock_wire_pack(HV_WIRE_SLOT_SESSION,0,0);
    CHECK(stock_wire_dispatch(&rax,&rcx,&rdx,&r8,&r10,&r11,0,&sess,&s,0));
    CHECK(r10==HV_WIRE_ACCEPTED && rax==HV_WIRE_ACK && sess.valid && sess.next_seq==1);
    /* Operation slot 32, seq 1: accepted, sequence advances. */
    rax=1; r10=HV_WIRE_SENTINEL;
    rcx=stock_wire_pack(HV_WIRE_SLOT_DIAG,1,0);
    CHECK(stock_wire_dispatch(&rax,&rcx,&rdx,&r8,&r10,&r11,0,&sess,&s,0));
    CHECK(r10==HV_WIRE_ACCEPTED && rax==77 && sess.next_seq==2);
    /* Replay of seq 1 rejected without advancing. */
    rax=1; r10=HV_WIRE_SENTINEL;
    CHECK(stock_wire_dispatch(&rax,&rcx,&rdx,&r8,&r10,&r11,0,&sess,&s,0));
    CHECK(r10==HV_WIRE_REJECTED && rax==HV_WIRE_FAILURE && sess.next_seq==2);
    /* Slot 35 counts the entries with an injected event where that counter is
     * compiled in. Elsewhere, and for a count that does not exist, it is
     * refused and the sequence stays. */
#if STOCK_EVENT_KICKS
    stock_event_kicks_book(&s.event_kicks,0,0x61,UINT64_C(0x80000301));                    /* no event */
    stock_event_kicks_book(&s.event_kicks,UINT64_C(0x80000301),0x41,0);                    /* another exit */
    stock_event_kicks_book(&s.event_kicks,UINT64_C(0x80000301),0x72,UINT64_C(0x80000301));
    stock_event_kicks_book(&s.event_kicks,UINT64_C(0x80000202),0x61,UINT64_C(0x7fffffff)); /* a kick, delivered */
    stock_event_kicks_book(&s.event_kicks,UINT64_C(0x80000202),0x61,UINT64_C(0x80000202)); /* a kick, interrupted */
    stock_event_kicks_book(&s.event_kicks,UINT64_C(0x80000301),0x61,0);
    CHECK(s.event_kicks.injected==5 && s.event_kicks.kicked==3 && s.event_kicks.cut==1);
#endif
    for (unsigned which=0;which<4;++which) {
        static const UINT64 count[3]={5,3,1};
        const int counted=STOCK_EVENT_KICKS && which<3;
        const UINT32 before=sess.next_seq;
        rax=1; r10=HV_WIRE_SENTINEL;
        rcx=stock_wire_pack(HV_WIRE_SLOT_EVENT_KICKS,before,which);
        CHECK(stock_wire_dispatch(&rax,&rcx,&rdx,&r8,&r10,&r11,0,&sess,&s,0));
        CHECK(r10==(counted ? HV_WIRE_ACCEPTED : HV_WIRE_REJECTED) && rax==(counted ? count[which] : HV_WIRE_FAILURE));
        CHECK(sess.next_seq==before+(counted ? 1u : 0u));
    }
    rax=1; r10=HV_WIRE_SENTINEL;
    rcx=stock_wire_pack(36,sess.next_seq,0);
    CHECK(stock_wire_dispatch(&rax,&rcx,&rdx,&r8,&r10,&r11,0,&sess,&s,0) && r10==HV_WIRE_REJECTED);
    /* Wrong tag rejected. */
    rax=1; r10=HV_WIRE_SENTINEL; r11^=1;
    const UINT32 next=sess.next_seq;
    rcx=stock_wire_pack(HV_WIRE_SLOT_DIAG,next,0);
    CHECK(stock_wire_dispatch(&rax,&rcx,&rdx,&r8,&r10,&r11,0,&sess,&s,0));
    CHECK(r10==HV_WIRE_REJECTED && sess.next_seq==next);
    /* Retire session. */
    r11=0xABCDEF0123456789ull;
    rax=1; r10=HV_WIRE_SENTINEL;
    rcx=stock_wire_pack(HV_WIRE_SLOT_SESSION,0,1);
    CHECK(stock_wire_dispatch(&rax,&rcx,&rdx,&r8,&r10,&r11,0,&sess,&s,0));
    CHECK(r10==HV_WIRE_ACCEPTED && rax==HV_WIRE_ACK && !sess.valid);
    /* Post-retire op rejected. */
    rax=1; r10=HV_WIRE_SENTINEL;
    CHECK(stock_wire_dispatch(&rax,&rcx,&rdx,&r8,&r10,&r11,0,&sess,&s,0));
    CHECK(r10==HV_WIRE_REJECTED && rax==HV_WIRE_FAILURE);
    /* Receipts: a limit for each kind, and the last one is marked once. */
    memset(&s,0,sizeof(s));
    for (unsigned n=1;n<=StockWireRefusedLines+3u;++n)
        CHECK(stock_wire_receipt(&s,0)==(n<StockWireRefusedLines ? StockWirePrint :
                                         n==StockWireRefusedLines ? StockWirePrintLast : StockWireQuiet));
    for (unsigned n=1;n<=StockWireAcceptedLines+3u;++n)
        CHECK(stock_wire_receipt(&s,1)==(n<StockWireAcceptedLines ? StockWirePrint :
                                         n==StockWireAcceptedLines ? StockWirePrintLast : StockWireQuiet));
    printf("diagnostic wire v5: establish/op/sequence/retire/refusal/receipt limit PASS\n");
    return 0;
}
