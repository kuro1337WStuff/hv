/* Host test of firmware/ip_uart.h, the guest's serial port: what the PC16550D data sheet
 * (SNLS378C, pp. 16-24) says a driver finds at a UART with nothing attached, and every
 * write of every value.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_uart_test.c */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "../../firmware/ip_uart.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
enum { Rbr=0, Thr=0, Dll=0, Ier=1, Dlm=1, Iir=2, Fcr=2, Lcr=3, Mcr=4, Lsr=5, Msr=6, Scr=7 };

static struct { IpUart u; uint8_t guard[32]; } box;
#define U (&box.u)

static void reset(void) { memset(&box.u,0,sizeof box.u); memset(box.guard,0xa5,sizeof box.guard); }
static uint8_t in(unsigned reg) { uint8_t byte=0xee; ip_uart_access(U,reg,1,&byte); return byte; }
static void out(unsigned reg, uint8_t value) { ip_uart_access(U,reg,0,&value); }
static int intact(void) { for (unsigned i=0;i<sizeof box.guard;++i) if (box.guard[i]!=0xa5) return 0; return 1; }

/* The state after a reset (p. 19, Table 3). */
static int check_reset(void)
{
    static const uint8_t want[8]={0,0,0x01,0,0,0x60,0,0};
    reset();
    for (unsigned reg=0;reg<8;++reg) CHECK(in(reg)==want[reg]);
    return 0;
}

/* What a driver does to find out whether there is a port. */
static int check_probe(void)
{
    reset();
    out(Lcr,0);
    out(Ier,0); CHECK(in(Ier)==0);
    out(Ier,0x0f); CHECK(in(Ier)==0x0f);
    out(Ier,0xf5); CHECK(in(Ier)==0x05);              /* bits 7:4 are always 0 */
    /* The divisor latches are other registers than RBR/THR and IER. */
    out(Lcr,0x80); out(Dll,0x5a); out(Dlm,0xa7);
    CHECK(in(Dll)==0x5a && in(Dlm)==0xa7 && in(Lcr)==0x80);
    out(Lcr,0x03);
    CHECK(in(Ier)==0x05 && in(Rbr)==0 && in(Rbr)!=0x5a && in(Lcr)==0x03);
    out(Lcr,0x83); CHECK(in(Dll)==0x5a && in(Dlm)==0xa7);
    out(Lcr,0x03);
    for (unsigned v=0;v<256;++v) { out(Scr,(uint8_t)v); CHECK(in(Scr)==v); }
    /* Outside loopback a byte goes to nobody, and MODEM status shows nobody. */
    out(Mcr,0x0f); CHECK(in(Mcr)==0x0f && in(Msr)==0);
    out(Thr,'x'); CHECK(in(Lsr)==0x60 && in(Rbr)==0 && in(Lsr)==0x60);
    out(Mcr,0xef); CHECK(in(Mcr)==0x0f);              /* bits 7:5 are always 0; bit 4 clear */
    out(Lsr,0xff); out(Msr,0xff); CHECK(in(Lsr)==0x60 && in(Msr)==0);
    CHECK(intact());
    return 0;
}

/* Loopback: what is sent is received (p. 23), 16 bytes with the FIFOs, one without. */
static int check_loopback(void)
{
    reset();
    out(Mcr,0x10);
    out(Fcr,0x07);
    for (unsigned round=0;round<2;++round) {          /* the second starts inside the FIFO */
        for (unsigned i=0;i<16;++i) out(Thr,(uint8_t)(0x30+i));
        CHECK(in(Lsr)==0x61);
        out(Thr,0x99);                                /* one too many: the FIFO keeps what it has */
        CHECK(intact());
        CHECK(in(Lsr)==0x63);
        CHECK(in(Lsr)==0x61);                         /* reading LSR takes the overrun back */
        for (unsigned i=0;i<16;++i) CHECK(in(Lsr)==0x61 && in(Rbr)==0x30+i);
        CHECK(in(Lsr)==0x60 && in(Rbr)==0 && in(Lsr)==0x60);
        for (unsigned i=0;i<5;++i) { out(Thr,(uint8_t)i); CHECK(in(Rbr)==i); }
    }
    out(Fcr,0x00);                                    /* one holding register */
    out(Thr,0x41); CHECK(in(Lsr)==0x61);
    out(Thr,0x42); CHECK(in(Lsr)==0x63);              /* overwritten: the newest is there */
    CHECK(in(Rbr)==0x42 && in(Lsr)==0x60);
    /* Nothing is received without loopback. */
    out(Mcr,0x00); out(Thr,0x43); CHECK(in(Lsr)==0x60);
    CHECK(intact());
    return 0;
}

static int check_fifo_control(void)
{
    reset();
    out(Mcr,0x10);
    out(Thr,1);
    out(Fcr,0x06); CHECK(in(Lsr)==0x61 && in(Iir)==0x01);   /* without bit 0 nothing is programmed */
    out(Fcr,0x01); CHECK(in(Lsr)==0x60 && in(Iir)==0xc1);   /* a change of mode clears the FIFOs */
    out(Thr,2); out(Thr,3);
    out(Fcr,0x01); CHECK(in(Lsr)==0x61);                    /* no change, nothing cleared */
    out(Fcr,0xc9); CHECK(in(Lsr)==0x61 && in(Iir)==0xc1);
    out(Fcr,0x05); CHECK(in(Lsr)==0x61);                    /* bit 2 clears the other FIFO */
    out(Fcr,0x03); CHECK(in(Lsr)==0x60 && in(Iir)==0xc1);   /* bit 1 clears the received bytes */
    out(Thr,4);
    out(Fcr,0x00); CHECK(in(Lsr)==0x60 && in(Iir)==0x01);
    return 0;
}

/* The interrupt identification (pp. 16, 21-23): what is indicated, though none is raised. */
static int check_iir(void)
{
    reset();
    out(Thr,'a'); CHECK(in(Iir)==0x01);               /* not enabled */
    out(Ier,0x02); CHECK(in(Iir)==0x02 && in(Iir)==0x01);
    out(Thr,'b'); CHECK(in(Iir)==0x02 && in(Iir)==0x01);
    out(Ier,0x02); CHECK(in(Iir)==0x01);              /* it was enabled: no new cause */
    out(Ier,0x00); CHECK(in(Iir)==0x01);
    out(Ier,0x02); CHECK(in(Iir)==0x02);
    out(Fcr,0x01); CHECK(in(Iir)==0xc2 && in(Iir)==0xc1);  /* the first after FCR0 changes is immediate */

    reset();
    out(Mcr,0x10);
    out(Ier,0x01); out(Thr,'c'); CHECK(in(Iir)==0x04 && in(Iir)==0x04);
    CHECK(in(Rbr)=='c' && in(Iir)==0x01);
    out(Ier,0x00); out(Thr,'d'); CHECK(in(Iir)==0x01);
    out(Ier,0x03);                                    /* received data is the higher level */
    CHECK(in(Iir)==0x04 && in(Iir)==0x04);
    CHECK(in(Rbr)=='d' && in(Iir)==0x02 && in(Iir)==0x01);
    out(Fcr,0x01); CHECK(in(Iir)==0xc2);
    out(Thr,'e'); CHECK(in(Iir)==0xc4 && in(Rbr)=='e' && in(Iir)==0xc2 && in(Iir)==0xc1);
    out(Ier,0x0d); out(Thr,'f'); CHECK(in(Rbr)=='f' && in(Iir)==0xc1);
    return 0;
}

/* MODEM status in loopback (pp. 23, 24). */
static int check_modem(void)
{
    reset();
    for (unsigned mcr=0;mcr<16;++mcr) {
        uint8_t want=0;
        if (mcr&0x02) want|=0x10;                     /* CTS is RTS */
        if (mcr&0x01) want|=0x20;                     /* DSR is DTR */
        if (mcr&0x04) want|=0x40;                     /* RI is OUT 1 */
        if (mcr&0x08) want|=0x80;                     /* DCD is OUT 2 */
        out(Mcr,(uint8_t)(0x10|mcr));
        CHECK((in(Msr)&0xf0)==want && in(Msr)==want);
    }
    reset();
    out(Mcr,0x1a); CHECK(in(Msr)==0x99 && in(Msr)==0x90);   /* the delta bits, read once */
    out(Mcr,0x15); CHECK(in(Msr)==0x6b && in(Msr)==0x60);   /* RI began: no trailing edge */
    out(Mcr,0x11); CHECK(in(Msr)==0x24);                    /* RI ended: TERI */
    out(Mcr,0x10); out(Mcr,0x11); CHECK(in(Msr)==0x22);     /* changes add up until read */
    out(Mcr,0x1f); out(Mcr,0x1f); CHECK(in(Msr)==0xf9 && in(Msr)==0xf0);
    out(Mcr,0x10); CHECK(in(Msr)==0x0f && in(Msr)==0x00);
    out(Mcr,0x1a); out(Mcr,0x0a); CHECK(in(Msr)==0x00);     /* out of loopback: nobody there */
    return 0;
}

/* Every write of every value, in both DLAB states, leaves registers that a 16550A can
 * show. */
static int check_all_writes(void)
{
    for (unsigned dlab=0;dlab<2;++dlab) for (unsigned reg=0;reg<8;++reg) for (unsigned value=0;value<256;++value)
        for (unsigned loop=0;loop<2;++loop) {
            reset();
            out(Mcr,(uint8_t)(loop<<4));
            out(Lcr,(uint8_t)(dlab<<7));
            uint8_t byte=(uint8_t)value;
            ip_uart_access(U,reg,0,&byte);
            CHECK(byte==value);
            if (reg!=Lcr) CHECK(U->lcr==dlab<<7);
            if (reg==Lcr) CHECK(in(Lcr)==value);
            if (reg==Scr) CHECK(in(Scr)==value);
            if (reg==Mcr) CHECK(in(Mcr)==(value&0x1f));
            if (reg==Ier) CHECK(in(Ier)==(dlab?value:value&0x0f));
            if (reg==Dll && dlab) CHECK(in(Dll)==value);
            out(Lcr,0);
            CHECK(!(in(Ier)&0xf0) && !(in(Mcr)&0xe0) && (in(Lsr)&0xfc)==0x60);
            const uint8_t iir=in(Iir);
            CHECK((iir&0x3f)==0x01 || (iir&0x3f)==0x02 || (iir&0x3f)==0x04);
            CHECK((iir&0xc0)==(reg==Fcr && value&1 ? 0xc0 : 0));
            CHECK(intact());
        }
    return 0;
}

int main(void)
{
    if (check_reset() || check_probe() || check_loopback() || check_fifo_control() || check_iir() ||
        check_modem() || check_all_writes()) return 1;
    puts("ip_uart: probe, loopback, FIFO, IIR, MODEM and every write passed");
    return 0;
}
