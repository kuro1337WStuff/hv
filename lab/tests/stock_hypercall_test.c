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
    /* Wrong tag rejected. */
    rax=1; r10=HV_WIRE_SENTINEL; r11^=1;
    rcx=stock_wire_pack(HV_WIRE_SLOT_DIAG,2,0);
    CHECK(stock_wire_dispatch(&rax,&rcx,&rdx,&r8,&r10,&r11,0,&sess,&s,0));
    CHECK(r10==HV_WIRE_REJECTED && sess.next_seq==2);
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
    printf("diagnostic wire v5: establish/op/sequence/retire/refusal PASS\n");
    return 0;
}
