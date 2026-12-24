/* Host test of firmware/ip_mov_store.h: the widths that ip_apic_store_test.c only sees refused.
 * The ways an address is written, the prefixes and the refusals are there, for the 32-bit
 * stores, and pass through the same decoder.
 *
 * Instructions written out by hand, with the length and the register that the encoding tables
 * of AMD APM vol. 3 (24594 Rev. 3.39, physical pp. 1335-1355, 1371, 1389, 1567-1568) give them.
 * Each one runs with 15 bytes in the VMCB, with exactly its own, and with one less, which has
 * to be refused.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_mov_store_test.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/ip_mov_store.h"

static __declspec(align(4096)) uint8_t vmcb[4096];
static IpBank bank;
static void put32(unsigned at, uint32_t v) { memcpy(vmcb+at,&v,4); }
static void put64(unsigned at, uint64_t v) { memcpy(vmcb+at,&v,8); }

/* Register n, with another value in each byte that a store can take. */
#define LOW(n) (0x10u+(n))
#define HIGH(n) (0x90u+(n))
#define WORD(n) (HIGH(n)<<8|LOW(n))
#define LONG(n) (0xa5a50000u|WORD(n))
#define full(n) (UINT64_C(0xdeadbeef00000000)|LONG(n))

enum { M64, M32, M16, L32 };                                /* L32: CS.L set without long mode */
static const struct { uint32_t attributes, efer; } mode[]={{0x29b,0x1500},{0xc9b,0x1000},{0x09b,0x1000},{0xe9b,0x1000}};
static const uint64_t Rip=UINT64_C(0xfffff80012345ffa), Where=UINT64_C(0xe0208003);

static void machine(int m, uint64_t info, const uint8_t *insn, unsigned count)
{
    memset(vmcb,0,sizeof vmcb);
    memcpy(vmcb+0xd1,insn,15);
    vmcb[0xd0]=(uint8_t)count;
    put64(0x078,info); put64(0x080,Where); put64(0x578,Rip);
    put32(0x410,mode[m].attributes<<16|0x10); put32(0x4d0,mode[m].efer);
    put64(0x5f8,full(0)); put64(0x5d8,full(4));
    bank.rcx=full(1); bank.rdx=full(2); bank.rbx=full(3); bank.rbp=full(5); bank.rsi=full(6); bank.rdi=full(7);
    bank.r8=full(8); bank.r9=full(9); bank.r10=full(10); bank.r11=full(11);
    bank.r12=full(12); bank.r13=full(13); bank.r14=full(14); bank.r15=full(15);
}

static void refused(int line, IpMovAnswer want)
{
    IpMovStore out, before;
    memset(&out,0x5a,sizeof out);
    before=out;
    const IpMovAnswer got=ip_mov_store(vmcb,&bank,&out);
    if (got!=want || memcmp(&out,&before,sizeof out)) {
        printf("line %d: failed: answer %d, not %d, or the store was written\n",line,(int)got,(int)want);
        exit(1);
    }
}

typedef struct { int line, mode; unsigned length, bytes; uint64_t value; uint8_t insn[16]; } Good;
#define D32 0x00,0x80,0x20,0xe0
static const Good good[]={
    /* 88 /r without REX: 4 to 7 are the second bytes of the first four */
    {__LINE__,M64,2,1,LOW(0),{0x88,0x03}},{__LINE__,M64,2,1,LOW(1),{0x88,0x0b}},
    {__LINE__,M64,2,1,LOW(2),{0x88,0x13}},{__LINE__,M64,2,1,LOW(3),{0x88,0x1f}},
    {__LINE__,M64,2,1,HIGH(0),{0x88,0x23}},{__LINE__,M64,2,1,HIGH(1),{0x88,0x2b}},
    {__LINE__,M64,2,1,HIGH(2),{0x88,0x33}},{__LINE__,M64,2,1,HIGH(3),{0x88,0x3b}},
    /* with any REX they are SPL, BPL, SIL and DIL */
    {__LINE__,M64,3,1,LOW(0),{0x40,0x88,0x03}},{__LINE__,M64,3,1,LOW(3),{0x40,0x88,0x1f}},
    {__LINE__,M64,3,1,LOW(4),{0x40,0x88,0x23}},{__LINE__,M64,3,1,LOW(5),{0x40,0x88,0x2b}},
    {__LINE__,M64,3,1,LOW(6),{0x40,0x88,0x33}},{__LINE__,M64,3,1,LOW(7),{0x41,0x88,0x3b}},
    {__LINE__,M64,3,1,LOW(8),{0x44,0x88,0x03}},{__LINE__,M64,3,1,LOW(12),{0x44,0x88,0x23}},
    {__LINE__,M64,3,1,LOW(15),{0x45,0x88,0x3b}},
    /* neither 66h nor REX.W makes a byte wider */
    {__LINE__,M64,3,1,HIGH(1),{0x66,0x88,0x2b}},
    {__LINE__,M64,3,1,LOW(5),{0x48,0x88,0x2b}},
    {__LINE__,M64,6,1,LOW(0),{0x88,0x05,D32}},
    {__LINE__,M32,2,1,HIGH(0),{0x88,0x23}},
    {__LINE__,M16,4,1,LOW(1),{0x88,0x0e,0x00,0x03}},
    {__LINE__,L32,5,1,LOW(1),{0x67,0x88,0x0e,0x00,0x03}},   /* 67h: a 16-bit address, as in 32-bit code */
    /* A2 */
    {__LINE__,M64,9,1,LOW(0),{0xa2,D32,0,0,0,0}},
    {__LINE__,M32,5,1,LOW(0),{0xa2,D32}},
    {__LINE__,M16,3,1,LOW(0),{0xa2,0x00,0x03}},
    /* C6 /0: one byte, whatever the operand size is */
    {__LINE__,M64,3,1,0x87,{0xc6,0x00,0x87}},
    {__LINE__,M64,4,1,0x87,{0x66,0xc6,0x00,0x87}},
    {__LINE__,M64,4,1,0x87,{0x48,0xc6,0x00,0x87}},
    {__LINE__,M64,7,1,0x87,{0xc6,0x05,D32,0x87}},
    {__LINE__,M32,7,1,0x87,{0xc6,0x05,D32,0x87}},
    /* two bytes: 89 /r, A3, C7 /0 */
    {__LINE__,M64,3,2,WORD(1),{0x66,0x89,0x0b}},
    {__LINE__,M64,3,2,WORD(4),{0x66,0x89,0x23}},
    {__LINE__,M64,4,2,WORD(4),{0x66,0x40,0x89,0x23}},
    {__LINE__,M64,4,2,WORD(13),{0x66,0x44,0x89,0x2b}},
    {__LINE__,M64,10,2,WORD(0),{0x66,0xa3,D32,0,0,0,0}},
    {__LINE__,M64,5,2,0x8765,{0x66,0xc7,0x00,0x65,0x87}},
    {__LINE__,M64,9,2,0x8765,{0x66,0xc7,0x05,D32,0x65,0x87}},
    {__LINE__,M64,6,2,0x8765,{0x66,0x44,0xc7,0x00,0x65,0x87}},
    {__LINE__,M32,3,2,WORD(6),{0x66,0x89,0x33}},
    {__LINE__,M32,5,2,0x8765,{0x66,0xc7,0x00,0x65,0x87}},
    {__LINE__,M16,2,2,WORD(1),{0x89,0x0f}},
    {__LINE__,M16,3,2,WORD(0),{0xa3,0x00,0x03}},
    {__LINE__,M16,4,2,0x8765,{0xc7,0x07,0x65,0x87}},
    /* four, at an address that the APIC would refuse */
    {__LINE__,M64,2,4,LONG(1),{0x89,0x0b}},
    {__LINE__,M64,6,4,0x87654321,{0xc7,0x00,0x21,0x43,0x65,0x87}},
    {__LINE__,M16,7,4,0x87654321,{0x66,0xc7,0x07,0x21,0x43,0x65,0x87}},
    /* eight, by REX.W, which wins over 66h; the immediate has four, with a sign */
    {__LINE__,M64,3,8,full(1),{0x48,0x89,0x0b}},
    {__LINE__,M64,3,8,full(3),{0x49,0x89,0x1a}},
    {__LINE__,M64,3,8,full(12),{0x4c,0x89,0x23}},
    {__LINE__,M64,4,8,full(1),{0x66,0x48,0x89,0x0b}},
    {__LINE__,M64,10,8,full(0),{0x48,0xa3,D32,0,0,0,0}},
    {__LINE__,M64,7,8,UINT64_C(0xffffffff87654321),{0x48,0xc7,0x00,0x21,0x43,0x65,0x87}},
    {__LINE__,M64,7,8,0x07654321,{0x48,0xc7,0x00,0x21,0x43,0x65,0x07}},
};

typedef struct { int line, mode; IpMovAnswer want; uint8_t insn[16]; } Bad;
static const Bad bad[]={
    {__LINE__,M64,IpMovForm,{0x88,0xc8}},              /* a register, no memory */
    {__LINE__,M64,IpMovForm,{0xc6,0xc0,0x87}},
    {__LINE__,M64,IpMovForm,{0xc6,0x08,0x87}},         /* not /0 */
    {__LINE__,M64,IpMovForm,{0x66,0x66,0x89,0x0b}},
    {__LINE__,M64,IpMovForm,{0xf0,0x88,0x0b}},
    {__LINE__,M64,IpMovForm,{0x8a,0x0b}},              /* loads */
    {__LINE__,M64,IpMovForm,{0xa0,D32}},
    {__LINE__,M64,IpMovForm,{0x86,0x0b}},              /* XCHG */
    {__LINE__,M64,IpMovForm,{0x08,0x0b}},              /* OR */
    {__LINE__,M64,IpMovForm,{0x8c,0x0b}},              /* MOV from a segment register */
    {__LINE__,M64,IpMovForm,{0xaa}},                   /* STOSB */
    {__LINE__,M32,IpMovForm,{0x44,0x88,0x0b}},         /* INC here, no REX */
};

int main(void)
{
    const uint64_t write=UINT64_C(0x100000007);
    for (unsigned i=0;i<sizeof good/sizeof good[0];++i) {
        const Good *g=&good[i];
        for (unsigned count=15;;count=g->length) {
            IpMovStore out={0};
            machine(g->mode,write,g->insn,count);
            const IpMovAnswer got=ip_mov_store(vmcb,&bank,&out);
            if (got || out.where!=Where || out.value!=g->value || out.bytes!=g->bytes || out.next!=Rip+g->length) {
                printf("line %d: failed: answer %d value %016llX bytes %u length %d\n",g->line,(int)got,out.value,out.bytes,
                       (int)(out.next-Rip));
                return 1;
            }
            if (count==g->length) break;
        }
        machine(g->mode,write,g->insn,g->length-1);
        refused(g->line,IpMovBytes);
    }
    for (unsigned i=0;i<sizeof bad/sizeof bad[0];++i) {
        machine(bad[i].mode,write,bad[i].insn,15);
        refused(bad[i].line,bad[i].want);
    }
    static const uint64_t kinds[]={UINT64_C(0x100000006),UINT64_C(0x100000005),UINT64_C(0x10000000f),
                                   UINT64_C(0x100000017),UINT64_C(0x200000007),7};
    for (unsigned i=0;i<sizeof kinds/sizeof kinds[0];++i) {
        machine(M64,kinds[i],good[0].insn,15);
        refused(__LINE__,IpMovKind);
    }
    /* A register written by its number: that one has the value, and no other has changed. */
    for (unsigned n=0;n<16;++n) {
        machine(M64,write,good[0].insn,15);
        ip_mov_put(vmcb,&bank,n,UINT64_C(0x0123456789abcdef));
        const uint64_t now[16]={*(uint64_t *)(vmcb+0x5f8),bank.rcx,bank.rdx,bank.rbx,*(uint64_t *)(vmcb+0x5d8),bank.rbp,bank.rsi,
                                bank.rdi,bank.r8,bank.r9,bank.r10,bank.r11,bank.r12,bank.r13,bank.r14,bank.r15};
        for (unsigned i=0;i<16;++i)
            if (now[i]!=(i==n ? UINT64_C(0x0123456789abcdef) : full(i))) { printf("line %d: failed: register %u of %u\n",__LINE__,i,n); return 1; }
    }
    /* What a stop says of an instruction that is not known. */
    char text[31];
    memset(vmcb+0xd0,0,16); memcpy(vmcb+0xd1,"\xf0\x0f\xb1\x0a\x90",5);
    memset(text,'?',sizeof text); vmcb[0xd0]=4;
    if (ip_mov_fetched(vmcb,text)!=4 || strcmp(text,"F00FB10A")) { printf("line %d: failed: %s\n",__LINE__,text); return 1; }
    for (int i=0;i<15;++i) vmcb[0xd1+i]=(uint8_t)(0xe1+i);
    vmcb[0xd0]=0xff;
    if (ip_mov_fetched(vmcb,text)!=15 || strcmp(text,"E1E2E3E4E5E6E7E8E9EAEBECEDEEEF")) { printf("line %d: failed: %s\n",__LINE__,text); return 1; }
    vmcb[0xd0]=0;
    if (ip_mov_fetched(vmcb,text) || text[0]) { printf("line %d: failed: %s\n",__LINE__,text); return 1; }
    puts("ip_mov_store: stores of one, two, four and eight bytes from registers and as immediates, and the others by name");
    return 0;
}
