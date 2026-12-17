/* Host-only: IOIO EXITINFO1 decoder. AMD APM vol. 2 (24593 r3.46) §15.10.2
 * Figure 15-2, §15.10.3.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_exit_ioio_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_exit_ioio.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
enum { In=1, Str=1<<2, Rep=1<<3, Sz8=1<<4, Sz16=1<<5, Sz32=1<<6, A16=1<<7, A32=1<<8, A64=1<<9 };
#define PORT(p) ((uint64_t)(p)<<16)
#define SEG(s) ((uint64_t)(s)<<10)

static int refused(uint64_t info, const char *why)
{
    StockIoio io;
    const char *got=stock_ioio_decode(info,&io);
    if (!got || strcmp(got,why)) { fprintf(stderr,"info %llx: got %s want %s\n",(unsigned long long)info,got?got:"(accepted)",why); return 0; }
    return 1;
}

int main(void)
{
    StockIoio io;
    /* Scalar forms, all three sizes, both directions. */
    CHECK(!stock_ioio_decode(PORT(0x3f8)|Sz8,&io) && io.port==0x3f8 && io.bytes==1 && !io.in && !io.string && !io.rep);
    CHECK(!stock_ioio_decode(PORT(0xcfc)|Sz32|In|A64,&io) && io.port==0xcfc && io.bytes==4 && io.in && !io.address_bytes && !io.segment);
    CHECK(!stock_ioio_decode(PORT(0xffff)|Sz16|In|A32,&io) && io.port==0xffff && io.bytes==2 && io.in);
    /* A scalar access has no memory operand: SEG and address-size bits are
     * not validated (the base accepted any) and are reported as 0. */
    CHECK(!stock_ioio_decode(PORT(0x70)|Sz8|SEG(3)|A16|A64,&io) && !io.address_bytes && !io.segment);
    CHECK(!stock_ioio_decode(PORT(0x70)|Sz8|SEG(7),&io));
    /* The two string encodings the board serves (stock_fw_cfg_ins.h literals). */
    CHECK(!stock_ioio_decode((UINT64_C(0x511)<<16)|(1u<<9)|0x1du,&io) && io.port==0x511 && io.in && io.string && io.rep &&
          io.bytes==1 && io.address_bytes==8 && io.segment==0);
    CHECK(!stock_ioio_decode(UINT64_C(0x05110e1c),&io) && io.port==0x511 && !io.in && io.string && io.rep &&
          io.bytes==1 && io.address_bytes==8 && io.segment==3);
    /* Other well-formed string forms decode; the handler decides support. */
    CHECK(!stock_ioio_decode(PORT(0x1f0)|Str|Rep|In|Sz16|A32,&io) && io.bytes==2 && io.address_bytes==4 && io.segment==0);
    CHECK(!stock_ioio_decode(PORT(0x1f0)|Str|Sz32|A16|SEG(5),&io) && !io.rep && io.bytes==4 && io.address_bytes==2 && io.segment==5);

    /* Negative: operand size must be exactly one of SZ8/SZ16/SZ32. */
    CHECK(refused(PORT(0x80),"IOIO OPERAND SIZE"));
    CHECK(refused(PORT(0x80)|Sz8|Sz16,"IOIO OPERAND SIZE") && refused(PORT(0x80)|Sz8|Sz32|In,"IOIO OPERAND SIZE") &&
          refused(PORT(0x80)|Sz16|Sz32,"IOIO OPERAND SIZE") && refused(PORT(0x80)|Sz8|Sz16|Sz32,"IOIO OPERAND SIZE"));
    CHECK(refused(PORT(0x511)|Str|Rep|In|A64,"IOIO OPERAND SIZE"));
    /* Negative: reserved bits 1, 15:13 and 63:32. */
    CHECK(refused(PORT(0x80)|Sz8|2,"IOIO RESERVED BITS") && refused(PORT(0x80)|Sz8|(1u<<13),"IOIO RESERVED BITS") &&
          refused(PORT(0x80)|Sz8|(1u<<15),"IOIO RESERVED BITS") && refused(PORT(0x80)|Sz8|(UINT64_C(1)<<32),"IOIO RESERVED BITS") &&
          refused(PORT(0x80)|Sz8|(UINT64_C(1)<<63),"IOIO RESERVED BITS"));
    /* Negative: string access needs exactly one address size. */
    CHECK(refused(PORT(0x511)|Str|Rep|In|Sz8,"IOIO ADDRESS SIZE") && refused(PORT(0x511)|Str|Rep|In|Sz8|A32|A64,"IOIO ADDRESS SIZE") &&
          refused(PORT(0x511)|Str|Sz8|A16|A32|A64,"IOIO ADDRESS SIZE"));
    /* Negative: segment. INS is always ES; OUTS takes ES..GS (0..5) only. */
    CHECK(refused(PORT(0x511)|Str|Rep|In|Sz8|A64|SEG(3),"IOIO SEGMENT") && refused(PORT(0x511)|Str|Rep|In|Sz8|A64|SEG(1),"IOIO SEGMENT"));
    CHECK(refused(PORT(0x511)|Str|Rep|Sz8|A64|SEG(6),"IOIO SEGMENT") && refused(PORT(0x511)|Str|Rep|Sz8|A64|SEG(7),"IOIO SEGMENT"));
    for (unsigned s=0;s<=5;++s) CHECK(!stock_ioio_decode(PORT(0x511)|Str|Rep|Sz8|A64|SEG(s),&io) && io.segment==s);
    /* Negative: REP is defined only with STR. */
    CHECK(refused(PORT(0x80)|Rep|Sz8,"IOIO REP WITHOUT STRING") && refused(PORT(0x80)|Rep|Sz8|In|A64,"IOIO REP WITHOUT STRING"));
    /* Exhaustive over the low 13 bits: accepted iff the documented rules hold. */
    for (uint32_t low=0;low<0x2000;++low) {
        unsigned size=(low>>4)&7, addr=(low>>7)&7, seg=(low>>10)&7;
        int str=(low>>2)&1, rep=(low>>3)&1, in=low&1;
        int ok=!(low&2) && (size==1||size==2||size==4) &&
               (str ? ((addr==1||addr==2||addr==4) && seg<=5 && !(in && seg)) : !rep);
        CHECK(!stock_ioio_decode(PORT(0x1234)|low,&io)==ok);
    }
    puts("stock exit ioio: PASS (scalar and string forms; bad size, segment, address size, reserved bits refused by name)");
    return 0;
}
