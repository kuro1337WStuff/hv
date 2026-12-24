/* Host test of firmware/ip_apic_store.h: instructions written out by hand, with the
 * length and the register that the encoding tables of AMD APM vol. 3 (24594 Rev. 3.39,
 * physical pp. 1335-1355, 1567-1568, 1904-1905) give them. Nothing here is computed the
 * way the header does it.
 *
 * Each store that is taken runs three times: with 15 bytes in the VMCB, with exactly its
 * own, and with one less, which has to be refused.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_apic_store_test.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/ip_apic_store.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n",__LINE__,#x); exit(1); } } while (0)

static __declspec(align(4096)) uint8_t vmcb[4096];
static IpBank bank;
static void put32(unsigned at, uint32_t v) { memcpy(vmcb+at,&v,4); }
static void put64(unsigned at, uint64_t v) { memcpy(vmcb+at,&v,8); }

/* What register n holds. The upper half must never show. */
#define R(n) (UINT32_C(0x01010101)*((n)+1))
static uint64_t full(unsigned n) { return UINT64_C(0xdeadbeef00000000)|R(n); }

/* The code modes: CS attributes at 412h (L bit 9, D bit 10; pp. 555-556, 562), EFER.LMA. */
enum { M64, M32, M16, Compat32, Compat16, Legacy32WithL };
static const struct { uint32_t attributes, efer; } mode[]={
    {0x29b,0x1500},{0xc9b,0x1000},{0x09b,0x1000},{0xc9b,0x1500},{0x09b,0x1500},{0xe9b,0x1000}
};

#define WRITE UINT64_C(0x100000007)
static const uint64_t Rip=UINT64_C(0xfffff80012345ffa);

static void machine(int m, uint64_t info, uint64_t where, const uint8_t *insn, unsigned bytes, unsigned count)
{
    memset(vmcb,0,sizeof vmcb);
    memset(vmcb+0xd1,0xcc,15);
    memcpy(vmcb+0xd1,insn,bytes<15?bytes:15);
    vmcb[0xd0]=(uint8_t)count;
    put64(0x070,0x400); put64(0x078,info); put64(0x080,where); put64(0x578,Rip);
    put32(0x410,mode[m].attributes<<16|0x10); put32(0x4d0,mode[m].efer);
    put64(0x5f8,full(0)); put64(0x5d8,full(4));
    bank.rcx=full(1); bank.rdx=full(2); bank.rbx=full(3); bank.rbp=full(5); bank.rsi=full(6); bank.rdi=full(7);
    bank.r8=full(8); bank.r9=full(9); bank.r10=full(10); bank.r11=full(11);
    bank.r12=full(12); bank.r13=full(13); bank.r14=full(14); bank.r15=full(15);
}

static void same(int line, const char *got, const char *want)
{
    if ((got && want) ? strcmp(got,want)!=0 : got!=want) {
        printf("line %d: failed: %s, not %s\n",line,got?got:"taken",want?want:"taken");
        exit(1);
    }
}

/* A refused store leaves the answer alone. */
static void refused(int line, const char *want)
{
    IpApicStore out={0x5a5a5a5a,0x5a5a5a5a,0x5a5a5a5a};
    same(line,ip_apic_store(vmcb,&bank,&out),want);
    if (out.offset!=0x5a5a5a5a || out.value!=0x5a5a5a5a || out.next!=0x5a5a5a5a) {
        printf("line %d: failed: refused, and yet an answer\n",line);
        exit(1);
    }
}

static void taken(int line, int m, const uint8_t *insn, unsigned length, uint32_t value)
{
    for (unsigned count=15;;count=length) {
        IpApicStore out={0,0,0};
        machine(m,WRITE,UINT64_C(0xfee00300),insn,length,count);
        same(line,ip_apic_store(vmcb,&bank,&out),0);
        if (out.offset!=0x300 || out.value!=value || out.next!=Rip+length) {
            printf("line %d: failed: offset %X value %08X length %d, not 300 %08X %u\n",line,out.offset,out.value,
                   (int)(out.next-Rip),value,length);
            exit(1);
        }
        if (count==length) break;
    }
    machine(m,WRITE,UINT64_C(0xfee00300),insn,length,length-1);
    refused(line,"APIC STORE BYTES");
}

typedef struct { int line, mode; unsigned length; uint32_t value; uint8_t insn[16]; } Good;
#define IMM 0x05,0x46,0x0c,0x00
#define VAL 0x000c4605
#define D32 0x00,0x03,0xe0,0xfe
static const Good good[]={
    /* ---- 64-bit code: 89 /r, one row for each way an address is written ---- */
    {__LINE__,M64,2,R(1),{0x89,0x08}},                    /* [rax], ecx */
    {__LINE__,M64,3,R(1),{0x89,0x48,0x10}},               /* disp8 */
    {__LINE__,M64,6,R(1),{0x89,0x88,D32}},                /* disp32 */
    {__LINE__,M64,6,R(1),{0x89,0x0d,D32}},                /* RIP-relative */
    {__LINE__,M64,7,R(1),{0x41,0x89,0x0d,D32}},           /* the same with REX.B, p. 1354 */
    {__LINE__,M64,4,R(1),{0x41,0x89,0x4d,0x00}},          /* [r13+0] */
    {__LINE__,M64,3,R(0),{0x89,0x04,0x08}},               /* SIB: [rax+rcx] */
    {__LINE__,M64,4,R(0),{0x89,0x44,0x24,0x20}},          /* [rsp+20h] */
    {__LINE__,M64,7,R(0),{0x89,0x04,0x25,D32}},           /* SIB without base: disp32 */
    {__LINE__,M64,4,R(0),{0x89,0x44,0x05,0x10}},          /* SIB base 101b, mod 01b: disp8 */
    {__LINE__,M64,7,R(0),{0x89,0x84,0x05,D32}},           /* the same, mod 10b: disp32 */
    {__LINE__,M64,8,R(15),{0x44,0x89,0x3c,0x25,D32}},     /* REX.R */
    /* every register once more */
    {__LINE__,M64,2,R(0),{0x89,0x03}},{__LINE__,M64,2,R(2),{0x89,0x13}},{__LINE__,M64,2,R(3),{0x89,0x1f}},
    {__LINE__,M64,2,R(4),{0x89,0x23}},{__LINE__,M64,2,R(5),{0x89,0x2b}},{__LINE__,M64,2,R(6),{0x89,0x33}},
    {__LINE__,M64,2,R(7),{0x89,0x3b}},{__LINE__,M64,3,R(8),{0x44,0x89,0x03}},{__LINE__,M64,3,R(9),{0x44,0x89,0x0b}},
    {__LINE__,M64,3,R(10),{0x44,0x89,0x13}},{__LINE__,M64,3,R(11),{0x44,0x89,0x1b}},{__LINE__,M64,3,R(12),{0x44,0x89,0x23}},
    {__LINE__,M64,3,R(13),{0x44,0x89,0x2b}},{__LINE__,M64,3,R(14),{0x44,0x89,0x33}},{__LINE__,M64,3,R(15),{0x44,0x89,0x3b}},
    /* C7 /0 */
    {__LINE__,M64,6,VAL,{0xc7,0x00,IMM}},
    {__LINE__,M64,7,VAL,{0xc7,0x40,0x10,IMM}},
    {__LINE__,M64,10,VAL,{0xc7,0x05,D32,IMM}},
    {__LINE__,M64,11,VAL,{0xc7,0x04,0x25,D32,IMM}},
    {__LINE__,M64,7,VAL,{0x44,0xc7,0x00,IMM}},            /* REX.R does not extend an opcode, p. 1352 */
    /* A3: the offset is as wide as an address */
    {__LINE__,M64,9,R(0),{0xa3,D32,0,0,0,0}},
    {__LINE__,M64,10,R(0),{0x44,0xa3,D32,0,0,0,0}},
    {__LINE__,M64,6,R(0),{0x67,0xa3,D32}},
    /* prefixes */
    {__LINE__,M64,3,R(1),{0x65,0x89,0x08}},
    {__LINE__,M64,3,R(1),{0x67,0x89,0x08}},
    {__LINE__,M64,7,R(1),{0x67,0x89,0x0d,D32}},           /* still RIP-relative, p. 1355 */
    {__LINE__,M64,4,R(1),{0x64,0x67,0x89,0x08}},
    {__LINE__,M64,4,R(9),{0x65,0x44,0x89,0x08}},
    {__LINE__,M64,6,R(1),{0x2e,0x3e,0x65,0x26,0x89,0x08}},/* null prefixes, p. 1340 */
    {__LINE__,M64,15,R(1),{0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x89,0x08}},
    /* ---- 32-bit code ---- */
    {__LINE__,M32,2,R(1),{0x89,0x08}},
    {__LINE__,M32,6,R(1),{0x89,0x0d,D32}},                /* absolute here, as long */
    {__LINE__,M32,5,R(0),{0xa3,D32}},
    {__LINE__,M32,4,R(0),{0x67,0xa3,0x00,0x03}},
    {__LINE__,M32,10,VAL,{0xc7,0x05,D32,IMM}},
    {__LINE__,M32,5,R(1),{0x67,0x89,0x0e,0x00,0x03}},     /* 16-bit address: disp16 */
    {__LINE__,M32,4,R(1),{0x67,0x89,0x48,0x10}},
    {__LINE__,M32,5,R(1),{0x67,0x89,0x88,0x00,0x03}},
    {__LINE__,M32,9,VAL,{0x67,0xc7,0x06,0x00,0x03,IMM}},
    {__LINE__,M32,3,R(1),{0x2e,0x89,0x08}},
    {__LINE__,Compat32,6,R(1),{0x89,0x0d,D32}},
    {__LINE__,Compat32,5,R(0),{0xa3,D32}},
    {__LINE__,Legacy32WithL,5,R(0),{0xa3,D32}},           /* L is reserved outside long mode, p. 562 */
    /* ---- 16-bit code: 66h makes the operand 32 bits wide ---- */
    {__LINE__,M16,3,R(1),{0x66,0x89,0x0f}},               /* [bx] */
    {__LINE__,M16,3,R(1),{0x66,0x89,0x0c}},               /* [si]: no SIB with 16-bit addresses */
    {__LINE__,M16,3,R(1),{0x66,0x89,0x0d}},               /* [di]: no disp32 either */
    {__LINE__,M16,5,R(1),{0x66,0x89,0x0e,0x00,0x03}},     /* disp16 */
    {__LINE__,M16,4,R(1),{0x66,0x89,0x4e,0x10}},          /* [bp+disp8] */
    {__LINE__,M16,5,R(1),{0x66,0x89,0x8e,0x00,0x03}},     /* [bp+disp16] */
    {__LINE__,M16,4,R(0),{0x66,0xa3,0x00,0x03}},
    {__LINE__,M16,9,VAL,{0x66,0xc7,0x06,0x00,0x03,IMM}},
    {__LINE__,M16,4,R(1),{0x66,0x67,0x89,0x08}},
    {__LINE__,M16,4,R(1),{0x67,0x66,0x89,0x08}},
    {__LINE__,M16,7,R(0),{0x67,0x66,0xa3,D32}},
    {__LINE__,M16,12,VAL,{0x66,0x67,0xc7,0x05,D32,IMM}},
    {__LINE__,Compat16,4,R(1),{0x66,0x67,0x89,0x08}},
};

typedef struct { int line, mode; const char *name; uint8_t insn[16]; } Bad;
static const Bad bad[]={
    /* another width */
    {__LINE__,M64,"APIC STORE SIZE",{0x48,0x89,0x08}},
    {__LINE__,M64,"APIC STORE SIZE",{0x66,0x89,0x08}},
    {__LINE__,M64,"APIC STORE SIZE",{0x66,0x48,0x89,0x08}},
    {__LINE__,M64,"APIC STORE SIZE",{0x48,0xc7,0x00,IMM}},
    {__LINE__,M64,"APIC STORE SIZE",{0x48,0xa3,D32}},
    {__LINE__,M64,"APIC STORE SIZE",{0x88,0x08}},
    {__LINE__,M64,"APIC STORE SIZE",{0xa2,D32}},
    {__LINE__,M64,"APIC STORE SIZE",{0xc6,0x00,0x05}},
    {__LINE__,M32,"APIC STORE SIZE",{0x66,0x89,0x08}},
    {__LINE__,M32,"APIC STORE SIZE",{0x66,0xc7,0x00,0x05,0x46}},
    {__LINE__,M16,"APIC STORE SIZE",{0x89,0x0f}},
    {__LINE__,M16,"APIC STORE SIZE",{0x67,0x89,0x08}},
    {__LINE__,M16,"APIC STORE SIZE",{0xa3,0x00,0x03}},
    /* two prefixes of one group */
    {__LINE__,M64,"APIC STORE FORM",{0x64,0x65,0x89,0x08}},
    {__LINE__,M64,"APIC STORE FORM",{0x67,0x67,0x89,0x08}},
    {__LINE__,M16,"APIC STORE FORM",{0x66,0x66,0x89,0x0f}},
    {__LINE__,M32,"APIC STORE FORM",{0x2e,0x3e,0x89,0x08}},
    /* prefixes that MOV does not take */
    {__LINE__,M64,"APIC STORE FORM",{0xf0,0x89,0x08}},
    {__LINE__,M64,"APIC STORE FORM",{0xf2,0x89,0x08}},
    {__LINE__,M64,"APIC STORE FORM",{0xf3,0x89,0x08}},
    /* REX has to be the last one, and is INC or DEC outside 64-bit code */
    {__LINE__,M64,"APIC STORE FORM",{0x44,0x44,0x89,0x08}},
    {__LINE__,M64,"APIC STORE FORM",{0x44,0x65,0x89,0x08}},
    {__LINE__,M32,"APIC STORE FORM",{0x44,0x89,0x08}},
    {__LINE__,Compat32,"APIC STORE FORM",{0x44,0x89,0x08}},
    /* no memory operand, or not /0 */
    {__LINE__,M64,"APIC STORE FORM",{0x89,0xc8}},
    {__LINE__,M64,"APIC STORE FORM",{0xc7,0xc0,IMM}},
    {__LINE__,M64,"APIC STORE FORM",{0xc7,0x08,IMM}},
    /* other instructions that access memory */
    {__LINE__,M64,"APIC STORE FORM",{0x8b,0x08}},         /* a load */
    {__LINE__,M64,"APIC STORE FORM",{0xa1,D32,0,0,0,0}},
    {__LINE__,M64,"APIC STORE FORM",{0x87,0x08}},         /* XCHG */
    {__LINE__,M64,"APIC STORE FORM",{0x09,0x08}},         /* OR */
    {__LINE__,M64,"APIC STORE FORM",{0xab}},              /* STOSD */
    {__LINE__,M64,"APIC STORE FORM",{0x0f,0xc3,0x08}},    /* MOVNTI */
};

static void faults(void)
{
    static const uint8_t store[]={0x89,0x08};
    static const struct { int line; uint64_t info; const char *want; } word[]={
        {__LINE__,UINT64_C(0x100000007),0},                 /* p. 1038: P, RW, US, final address */
        {__LINE__,UINT64_C(0x100000003),0},
        {__LINE__,UINT64_C(0x100000006),"APIC FAULT KIND"}, /* the page is not there */
        {__LINE__,UINT64_C(0x100000005),"APIC FAULT KIND"}, /* no write */
        {__LINE__,UINT64_C(0x10000000f),"APIC FAULT KIND"}, /* reserved bit */
        {__LINE__,UINT64_C(0x100000015),"APIC FAULT KIND"}, /* code read */
        {__LINE__,UINT64_C(0x100000017),"APIC FAULT KIND"},
        {__LINE__,UINT64_C(0x100000047),"APIC FAULT KIND"}, /* shadow stack */
        {__LINE__,UINT64_C(0x200000007),"APIC FAULT KIND"}, /* the guest's page tables */
        {__LINE__,UINT64_C(0x300000007),"APIC FAULT KIND"},
        {__LINE__,UINT64_C(0x2100000007),"APIC FAULT KIND"},
        {__LINE__,UINT64_C(0x4100000007),"APIC FAULT KIND"},
        {__LINE__,7,"APIC FAULT KIND"},
    };
    for (unsigned i=0;i<sizeof word/sizeof word[0];++i) {
        machine(M64,word[i].info,UINT64_C(0xfee00300),store,2,15);
        if (word[i].want) { refused(word[i].line,word[i].want); continue; }
        IpApicStore out={0,0,0};
        same(word[i].line,ip_apic_store(vmcb,&bank,&out),0);
        CHECK(out.offset==0x300 && out.value==R(1) && out.next==Rip+2);
    }
}

static void places(void)
{
    static const uint8_t store[]={0x89,0x08};
    for (uint32_t at=0;at<0x1000;++at) {
        IpApicStore out={0,0,0};
        machine(M64,WRITE,UINT64_C(0xfee00000)+at,store,2,15);
        if (at&3) { refused(__LINE__,"APIC STORE SIZE"); continue; }
        CHECK(!ip_apic_store(vmcb,&bank,&out) && out.offset==at);
    }
}

int main(void)
{
    static const uint8_t none[]={0x89,0x08};
    static const uint8_t endless[]={0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x2e,0x89,0x08};
    for (unsigned i=0;i<sizeof good/sizeof good[0];++i)
        taken(good[i].line,good[i].mode,good[i].insn,good[i].length,good[i].value);
    for (unsigned i=0;i<sizeof bad/sizeof bad[0];++i) {
        machine(bad[i].mode,WRITE,UINT64_C(0xfee00300),bad[i].insn,15,15);
        refused(bad[i].line,bad[i].name);
    }
    machine(M64,WRITE,UINT64_C(0xfee00300),none,2,0);     /* nothing was fetched, p. 997 */
    refused(__LINE__,"APIC STORE BYTES");
    machine(M64,WRITE,UINT64_C(0xfee00300),endless,16,15); /* 16 bytes are no instruction, p. 1330 */
    refused(__LINE__,"APIC STORE BYTES");
    faults();
    places();
    puts("ip_apic_store: every MOV store in 64-, 32- and 16-bit code, and each other access by name");
    return 0;
}
