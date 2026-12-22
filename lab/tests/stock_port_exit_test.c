/* Host-only: stock_port_exit on an authored VMCB and a cold board model.
 * AMD APM vol. 2 (24593 r3.46) §15.10.2-15.10.3. No host port I/O, media or VM.
 * The VMCB is not a page of the control arena, whose first page is poisoned
 * and must stay as it was. The fw_cfg streams refuse here before they reach a
 * nested table: stock_dram_npt_test.c drives them over one.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_port_exit_test.c */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define HV_STANDALONE_L2 1
#define HV_STOCK_UEFI 1
#define HV_STOCK_DRAM 1
#define EFI_PAGE_SIZE 4096
#define FALSE 0
#define TRUE 1
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
typedef int BOOLEAN;
#ifdef _MSC_VER
#include <intrin.h>
#else
extern UINT64 __readmsr(unsigned int);
#endif
#include "../../firmware/fixed_vmcb.h"
#include "../../firmware/q35_low_ram.h"
#include "../../firmware/hv_sha256.h"
static Q35LowRam stock_ram;
#include "../../firmware/stock_port_exit.h"
static StockPortLast vport; /* the one vCPU's port last-call record (StockVcpu.port) */
static StockEvents ev;      /* the one vCPU's event state (StockVcpu.events) */
/* Board diagnostics sinks declared by stock_pei_ports.h under HV_STOCK_UEFI. */
static void stock_uart(const char *s) { (void)s; }
static void stock_uart_hex(UINT64 v) { (void)v; }

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); return 1; } } while (0)
static _Alignas(4096) UINT8 page[EFI_PAGE_SIZE];
static UINT8 *const vmcb=page;                        /* the VMCB of the vCPU */
static _Alignas(4096) UINT8 arena_bytes[Pages*EFI_PAGE_SIZE];
static StockArena *const arena=(StockArena *)arena_bytes; /* control arena of the string forms */
enum { Poison=0xe7 };                                 /* fills arena page Vmcb */
static int poison_kept(void)
{
    for (unsigned i=0;i<EFI_PAGE_SIZE;++i) if (w01_page(arena,Vmcb)[i]!=Poison) return 0;
    return 1;
}
static UINT64 frame[14];
static StockPeiPorts board=STOCK_PEI_COLD(&stock_ram);
enum { In=1, Str=1<<2, Rep=1<<3, Sz8=1<<4, Sz16=1<<5, Sz32=1<<6, A16=1<<7, A32=1<<8, A64=1<<9 };
#define PORT(p) ((UINT64)(p)<<16)
#define SEG(s) ((UINT64)(s)<<10)

/* Plain 64-bit CPL0 guest stopped on a two-byte IN/OUT at 0x800000. */
static void stopped(UINT64 info)
{
    FIELD(UINT64,ExitCode)=0x7b; FIELD(UINT64,Info1)=info;
    FIELD(UINT64,Rip)=0x800000; FIELD(UINT64,Info2)=0x800002; FIELD(UINT64,NextRip)=0;
    FIELD(UINT16,Cs+2)=0x29b; FIELD(UINT64,Cr0)=0x80000033u; FIELD(UINT64,GuestEfer)=SVME|0xd01;
    FIELD(UINT64,Cr4)=0x6f8; FIELD(UINT64,Flags)=2; FIELD(UINT64,Dr7)=0x400;
    FIELD(UINT8,0x4cb)=0; FIELD(UINT32,0x68)=0; FIELD(UINT32,0x88)=0;
    FIELD(UINT64,Rax)=UINT64_C(0x12345678800000b2);
}
/* A refusal names its reason and changes neither the VMCB nor the GPR bank. */
static int refused(UINT64 info, const char *why)
{
    UINT8 save[EFI_PAGE_SIZE]; UINT64 regs[14];
    stopped(info);
    memcpy(save,page,sizeof(save)); memcpy(regs,frame,sizeof(regs));
    BOOLEAN ok=stock_port_exit(vmcb,arena,&board,frame,&vport,&ev);
    if (ok || !vport.refusal || strcmp(vport.refusal,why)) {
        fprintf(stderr,"info %llx: %s, reason %s, want %s\n",(unsigned long long)info,ok?"served":"refused",
                vport.refusal?vport.refusal:"(none)",why);
        return 0;
    }
    return !memcmp(save,page,sizeof(save)) && !memcmp(regs,frame,sizeof(regs));
}

/* A served access retires to EXITINFO2 and clears the refusal name. */
static int served(void)
{
    if (!stock_port_exit(vmcb,arena,&board,frame,&vport,&ev)) { fprintf(stderr,"refused: %s\n",vport.refusal?vport.refusal:"(none)"); return 0; }
    return !vport.refusal && FIELD(UINT64,Rip)==0x800002;
}

int main(void)
{
    /* The board serves ports only once its DRAM owner is admitted; no
     * access in this test dereferences the backing. */
    static UINT8 backing[16];
    stock_ram.backing_pa=(UINTN)backing;
    memset(w01_page(arena,Vmcb),Poison,EFI_PAGE_SIZE);
    /* Scalar OUT then IN on the PIC mask port: retire through EXITINFO2
     * (nRIP is 0 here and must not be used); byte IN keeps RAX bits 63:8. */
    stopped(PORT(0x21)|Sz8|A64);
    CHECK(served() && FIELD(UINT64,Rax)==UINT64_C(0x12345678800000b2));
    stopped(PORT(0x21)|Sz8|A64|In); FIELD(UINT64,Rax)=UINT64_C(0xabcdeeffffffff00);
    CHECK(served() && FIELD(UINT64,Rax)==UINT64_C(0xabcdeeffffffffb2));
    /* Dword IN zero-extends into RAX. */
    stopped(PORT(0xcd8)|Sz32|A64|In); FIELD(UINT64,Rax)=UINT64_C(0xabcdeeff00000000);
    CHECK(served() && FIELD(UINT64,Rax)==0xffffffffu);
    /* A scalar access is served whatever its SEG / address-size bits say. */
    stopped(PORT(0x21)|Sz8|In|SEG(3)|A16|A32); CHECK(served());

    /* Negative: malformed or unsupported EXITINFO1 is refused by name. */
    CHECK(refused(PORT(0x21)|A64,"IOIO OPERAND SIZE"));
    CHECK(refused(PORT(0x21)|Sz8|Sz16|A64,"IOIO OPERAND SIZE"));
    CHECK(refused(PORT(0x21)|Sz8|(1u<<13),"IOIO RESERVED BITS"));
    CHECK(refused(PORT(0x21)|Sz8|(UINT64_C(1)<<32),"IOIO RESERVED BITS"));
    CHECK(refused(PORT(0x21)|Sz8|Rep,"IOIO REP WITHOUT STRING"));
    CHECK(refused(PORT(0x511)|Str|Rep|In|Sz8|A64|SEG(3),"IOIO SEGMENT"));
    CHECK(refused(PORT(0x511)|Str|Rep|Sz8|A64|SEG(6),"IOIO SEGMENT"));
    CHECK(refused(PORT(0x511)|Str|Rep|In|Sz8,"IOIO ADDRESS SIZE"));
    /* Well-formed string accesses the board does not serve: other port,
     * width, address size, segment, or no REP. */
    CHECK(refused(PORT(0x1f0)|Str|Rep|In|Sz8|A64,"IOIO STRING FORM"));
    CHECK(refused(PORT(0x511)|Str|Rep|In|Sz16|A64,"IOIO STRING FORM"));
    CHECK(refused(PORT(0x511)|Str|Rep|In|Sz8|A32,"IOIO STRING FORM"));
    CHECK(refused(PORT(0x511)|Str|In|Sz8|A64,"IOIO STRING FORM"));
    CHECK(refused(PORT(0x511)|Str|Rep|Sz8|A64,"IOIO STRING FORM"));        /* OUTSB from ES */
    CHECK(refused(PORT(0x511)|Str|Rep|Sz8|A64|SEG(5),"IOIO STRING FORM")); /* OUTSB from GS */
    /* The served string encodings reach the fw_cfg stream, which refuses
     * here because this model has no guest paging or DRAM behind it. */
    CHECK(refused((UINT64_C(0x511)<<16)|(1u<<9)|0x1du,"IOIO FW_CFG STREAM"));
    CHECK(refused(UINT64_C(0x05110e1c),"IOIO FW_CFG STREAM"));
    /* EXITINFO2 must be 1..15 bytes past RIP and canonical. */
    stopped(PORT(0x21)|Sz8|A64); FIELD(UINT64,Info2)=0x800000;
    CHECK(!stock_port_exit(vmcb,arena,&board,frame,&vport,&ev) && !strcmp(vport.refusal,"IOIO NEXT RIP") && FIELD(UINT64,Rip)==0x800000);
    stopped(PORT(0x21)|Sz8|A64); FIELD(UINT64,Info2)=0x800010;
    CHECK(!stock_port_exit(vmcb,arena,&board,frame,&vport,&ev) && !strcmp(vport.refusal,"IOIO NEXT RIP"));
    stopped(PORT(0x21)|Sz8|A64); FIELD(UINT64,Rip)=UINT64_C(0x00007fffffffffff); FIELD(UINT64,Info2)=UINT64_C(0x0000800000000001);
    CHECK(!stock_port_exit(vmcb,arena,&board,frame,&vport,&ev) && !strcmp(vport.refusal,"IOIO NEXT RIP"));
    /* Mode, pending delivery and wrong exit code are preconditions. */
    stopped(PORT(0x21)|Sz8|A64); FIELD(UINT8,0x4cb)=3;
    CHECK(!stock_port_exit(vmcb,arena,&board,frame,&vport,&ev) && !strcmp(vport.refusal,"IOIO PRECONDITION"));
    stopped(PORT(0x21)|Sz8|A64); FIELD(UINT16,Cs+2)=0xc9b;
    CHECK(!stock_port_exit(vmcb,arena,&board,frame,&vport,&ev) && !strcmp(vport.refusal,"IOIO PRECONDITION"));
    stopped(PORT(0x21)|Sz8|A64); FIELD(UINT32,0x88)=1u<<31;
    CHECK(!stock_port_exit(vmcb,arena,&board,frame,&vport,&ev) && !strcmp(vport.refusal,"IOIO PRECONDITION"));
    stopped(PORT(0x21)|Sz8|A64); FIELD(UINT64,ExitCode)=0x7c;
    CHECK(!stock_port_exit(vmcb,arena,&board,frame,&vport,&ev) && !strcmp(vport.refusal,"IOIO PRECONDITION"));
    CHECK(poison_kept());
    puts("stock port exit: PASS (scalar IN/OUT via EXITINFO2; malformed and unsupported forms refused by name, unchanged)");
    return 0;
}
