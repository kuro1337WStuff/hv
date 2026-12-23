/** @file Host check of the guest's real-time clock (firmware/q35_rtc.h) at its
 * ports, and of the one reading of the machine's own clock chip
 * (firmware/stock_machine_date.h). No guest instruction runs, and no port of
 * this machine is touched: the chip is a model here.
 *
 * The expected dates do not come from the code under test. They are written
 * out, or come from _gmtime64_s of the C library (1970 to 3000); a byte's BCD
 * form is made by printing the number in decimal and reading it as
 * hexadecimal.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\q35_rtc_test.c /Fobuild\q35_rtc_test.obj /Febuild\q35_rtc_test.exe */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
/* UEFI 2.11 §2.3.1 base types the board headers expect from the EFI prelude. */
typedef unsigned char BOOLEAN;
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
#define FALSE 0
#define TRUE 1
#include "../../firmware/stock_pei_ports.h"
#include "../../firmware/stock_machine_date.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
#define SECOND UINT64_C(1000000000)
enum { A=0x0a, B=0x0b, C=0x0c, D=0x0d, Century=0x32, Set=0x80, Pie=0x40, Aie=0x20, Uie=0x10, Bin=4, H24=2 };

static uint64_t seed=UINT64_C(0x9e3779b97f4a7c15);
static uint64_t rnd(void) { seed^=seed<<13; seed^=seed>>7; seed^=seed<<17; return seed>>8; }

/* ---- the board and the guest's two port instructions ---- */
static Q35LowRam ram;
static StockPeiPorts board;
static uint64_t now, cost; /* board time; what one port access of the guest takes */
static uint64_t elapsed(void *context) { (void)context; return now; }
static void out(uint16_t port, uint8_t value)
{
    uint32_t v=value;
    now+=cost;
    if (!stock_pei_port(&board,port,1,0,&v)) { fprintf(stderr,"write of %02x to %x refused\n",value,port); exit(1); }
}
static uint8_t in(uint16_t port)
{
    uint32_t v=0xcafef00d;
    now+=cost;
    if (!stock_pei_port(&board,port,1,1,&v) || v>0xff) { fprintf(stderr,"read of %x refused\n",port); exit(1); }
    return (uint8_t)v;
}
static uint8_t get(uint8_t reg) { out(0x70,reg); return in(0x71); }
static void put(uint8_t reg, uint8_t value) { out(0x70,reg); out(0x71,value); }

/* ---- the independent calendar ---- */
static uint8_t bcd(int number) { char text[8]; snprintf(text,sizeof text,"%d",number); return (uint8_t)strtol(text,0,16); }
static struct tm calendar(int64_t unix_seconds)
{
    struct tm t; const __time64_t s=unix_seconds;
    if (_gmtime64_s(&t,&s)) { fputs("no such date\n",stderr); exit(1); }
    return t;
}
static uint8_t number_of(int value, int mode) { return mode&Bin ? (uint8_t)value : bcd(value); }
static uint8_t hour_of(int hour, int mode)
{
    static const int face[24]={12,1,2,3,4,5,6,7,8,9,10,11,12,1,2,3,4,5,6,7,8,9,10,11};
    return mode&H24 ? number_of(hour,mode) : (uint8_t)(number_of(face[hour],mode)+(hour>11 ? 128 : 0));
}
/* Seconds, minutes, hours, weekday, day, month, year, century. */
static const uint8_t field[8]={0,2,4,6,7,8,9,Century};
static void bytes_of(int64_t unix_seconds, int mode, uint8_t want[8])
{
    const struct tm t=calendar(unix_seconds);
    want[0]=number_of(t.tm_sec,mode); want[1]=number_of(t.tm_min,mode); want[2]=hour_of(t.tm_hour,mode);
    want[3]=number_of(t.tm_wday+1,mode); want[4]=number_of(t.tm_mday,mode); want[5]=number_of(t.tm_mon+1,mode);
    want[6]=number_of(t.tm_year%100,mode); want[7]=bcd((t.tm_year+1900)/100);
}
static int shows(int64_t unix_seconds, int mode)
{
    uint8_t want[8];
    bytes_of(unix_seconds,mode,want);
    for (int i=0;i<8;++i) {
        const uint8_t got=get(field[i]);
        if (got!=want[i]) { fprintf(stderr,"index %02x reads %02x, not %02x (unix %lld, mode %d)\n",field[i],got,want[i],(long long)unix_seconds,mode); return 0; }
    }
    return 1;
}
static Q35RtcDate date_of(int64_t unix_seconds)
{
    const struct tm t=calendar(unix_seconds);
    const Q35RtcDate d={(uint32_t)t.tm_year+1900u,(uint8_t)(t.tm_mon+1),(uint8_t)t.tm_mday,(uint8_t)t.tm_hour,(uint8_t)t.tm_min,(uint8_t)t.tm_sec};
    return d;
}
/* A cold board whose guest's clock starts at this date. */
static void cold(uint32_t year, int month, int day, int hour, int minute, int second)
{
    const StockPeiPorts fresh=STOCK_PEI_COLD(&ram);
    const Q35RtcDate d={year,(uint8_t)month,(uint8_t)day,(uint8_t)hour,(uint8_t)minute,(uint8_t)second};
    board=fresh; board.elapsed_ns=elapsed; now=0; cost=0;
    if (!q35_low_ram_bind(&ram,UINT64_C(0x163200000),Q35_LOW_DRAM_BYTES)) exit(1);
    q35_rtc_start(&ram,&d);
}
static void cold_at(int64_t unix_seconds)
{
    const Q35RtcDate d=date_of(unix_seconds);
    cold(d.year,d.month,d.day,d.hour,d.minute,d.second);
}
/* What the clock reads now, as text: weekday, then century, year, month, day,
 * hours, minutes, seconds, two hexadecimal digits each. */
static const char *face(void)
{
    static char text[2][32]; static int n; n^=1;
    const int w=get(6), c=get(Century), y=get(9), m=get(8), d=get(7), h=get(4), i=get(2), s=get(0);
    snprintf(text[n],sizeof text[n],"%02x %02x%02x-%02x-%02x %02x:%02x:%02x",w,c,y,m,d,h,i,s);
    return text[n];
}
#define FACE(expected) do { const char *is=face(); if (strcmp(is,expected)) { fprintf(stderr,"line %d: %s, not %s\n",__LINE__,is,expected); return 1; } } while (0)

/* The turns of the calendar, written out. Sunday is 1. */
static int turns(void)
{
    cold(2026,12,22,18,5,9); FACE("03 2026-12-22 18:05:09");
    now=SECOND-1; FACE("03 2026-12-22 18:05:09");
    now=SECOND;   FACE("03 2026-12-22 18:05:10");
    cold(2026,12,31,23,59,59); now=SECOND; FACE("06 2027-01-01 00:00:00");
    cold(2028,2,28,23,59,59);  now=SECOND; FACE("03 2028-02-29 00:00:00");
    now+=86400*SECOND;                     FACE("04 2028-03-01 00:00:00");
    cold(2027,2,28,23,59,59);  now=SECOND; FACE("02 2027-03-01 00:00:00");
    cold(1999,12,31,23,59,59); now=SECOND; FACE("07 2000-01-01 00:00:00");
    cold(2000,2,28,23,59,59);  now=SECOND; FACE("03 2000-02-29 00:00:00");
    cold(2099,12,31,23,59,59); now=SECOND; FACE("06 2100-01-01 00:00:00");
    cold(2100,2,28,23,59,59);  now=SECOND; FACE("02 2100-03-01 00:00:00");
    cold(2026,4,30,23,59,59);  now=SECOND; FACE("06 2026-05-01 00:00:00");
    cold(9999,12,31,23,59,59); now=SECOND; CHECK(!strcmp(face()+3,"0000-01-01 00:00:00"));
    /* One access after a long time: 400 days, and 400 years of 146097 days. */
    cold(2026,12,22,18,5,9); now=UINT64_C(400)*86400*SECOND; FACE("04 2028-01-26 18:05:09");
    cold(2026,12,22,18,5,9); now=UINT64_C(146097)*86400*SECOND; FACE("03 2426-12-22 18:05:09");
    return 0;
}

/* The hours in the four formats (data sheet Table 3). */
static int hours(void)
{
    static const struct { int hour; uint8_t b24, n24, b12, n12; } row[]={
        {0,0x00,0x00,0x12,0x0c},{1,0x01,0x01,0x01,0x01},{9,0x09,0x09,0x09,0x09},{10,0x10,0x0a,0x10,0x0a},{11,0x11,0x0b,0x11,0x0b},
        {12,0x12,0x0c,0x92,0x8c},{13,0x13,0x0d,0x81,0x81},{21,0x21,0x15,0x89,0x89},{22,0x22,0x16,0x90,0x8a},{23,0x23,0x17,0x91,0x8b}};
    for (int i=0;i<(int)(sizeof row/sizeof row[0]);++i) for (int mode=0;mode<8;mode+=2) {
        const uint8_t want=mode==0 ? row[i].b12 : mode==H24 ? row[i].b24 : mode==Bin ? row[i].n12 : row[i].n24;
        /* The hour before is written by the guest, and the clock turns it. */
        const int before=(row[i].hour+23)%24;
        cold(2026,12,22,0,0,0);
        put(B,(uint8_t)(Set|mode));
        put(4,hour_of(before,mode)); put(2,number_of(59,mode)); put(0,number_of(59,mode));
        put(7,number_of(22,mode)); put(8,number_of(12,mode)); put(9,number_of(26,mode)); put(6,3);
        put(B,(uint8_t)mode);
        now=SECOND;
        CHECK(get(4)==want && get(2)==0 && get(0)==0 && get(B)==mode);
        CHECK(get(7)==number_of(before==23 ? 23 : 22,mode));
    }
    return 0;
}

/* Random dates and steps of time in every format, against the C library. The
 * guest sets the date itself, as the data sheet has it (physical p. 11). */
static int against_the_library(void)
{
    for (int n=0;n<20000;++n) {
        const int mode=(int)(rnd()%4)*2;
        const int64_t from=(int64_t)(rnd()%UINT64_C(25000000000)); /* 1970 to 2762 */
        uint8_t bytes[8];
        cold(2000,1,1,0,0,0);
        now=rnd()%(5*SECOND);
        const uint64_t set_at=now/SECOND;
        bytes_of(from,mode,bytes);
        put(B,(uint8_t)(Set|mode));
        for (int i=0;i<8;++i) put(field[i],bytes[i]);
        put(B,(uint8_t)mode);
        CHECK(shows(from,mode));
        for (int step=0;step<4;++step) {
            static const uint64_t span[]={3,100000,40000000,1500000000}; /* seconds: a few, a day, a year, 47 years */
            now+=rnd()%(span[rnd()%4]*SECOND);
            CHECK(shows(from+(int64_t)(now/SECOND-set_at),mode));
        }
    }
    /* Every day of 130 years, one access per day. */
    cold(1970,1,1,0,0,0);
    for (int64_t day=0;day<47500;++day) { now=(uint64_t)day*86400*SECOND; CHECK(shows(day*86400,H24)); }
    return 0;
}

/* Update in progress: 244 us and 1984 us before the bytes change, and never
 * while SET is 1 or the divider is held. */
static int update_in_progress(void)
{
    cold(2026,12,31,23,59,59);
    now=SECOND-2228001; CHECK(get(A)==0x26);
    now=SECOND-2228000; CHECK(get(A)==0xa6 && get(0)==0x59 && get(9)==0x26);
    now=SECOND-1;       CHECK(get(A)==0xa6 && get(0)==0x59);
    now=SECOND;         CHECK(get(A)==0x26 && get(0)==0x00 && get(9)==0x27);
    now=2*SECOND-1;     CHECK(get(A)==0xa6);
    put(B,Set|H24);     CHECK(get(A)==0x26);
    put(B,H24);         CHECK(get(A)==0xa6);
    put(A,0x76);        CHECK(get(A)==0x76);
    /* The bit cannot be written. */
    cold(2026,12,31,23,59,59);
    put(A,0xa6); CHECK(get(A)==0x26);
    return 0;
}

/* The firmware's reading of the clock (edk2 556dcfb4, PcRtc.c:
 * RtcReadTimeDateOrFail) while time passes at every access: it either sees that
 * an update crossed it or has the time of one moment. */
static int read_across_a_second(void)
{
    unsigned crossed=0, good=0, second_changed=0;
    for (int n=0;n<200000;++n) {
        const int64_t from=INT64_C(1798761540)+(int64_t)(rnd()%60); /* the last minute of 2026 */
        cold_at(from);
        cost=200+rnd()%60000;
        now=SECOND*(1+rnd()%30)-rnd()%4000000;
        while (get(A)&0x80) {}
        const uint64_t begin=now;
        uint8_t got[6], want[8]; static const uint8_t order[6]={0,2,4,7,8,9};
        for (int i=0;i<6;++i) got[i]=get(order[i]);
        const int uip=get(A)&0x80, again=get(0);
        if (uip) { ++crossed; continue; }
        if (again!=got[0]) { ++second_changed; continue; }
        CHECK(begin/SECOND==now/SECOND);
        bytes_of(from+(int64_t)(now/SECOND),H24,want);
        CHECK(got[0]==want[0] && got[1]==want[1] && got[2]==want[2] && got[3]==want[4] && got[4]==want[5] && got[5]==want[6]);
        ++good;
    }
    CHECK(crossed>1000 && good>1000);
    /* A clear UIP bit is a promise of 244 us (data sheet, physical p. 14): no
     * access in that time sees the bytes change. */
    for (int n=0;n<200000;++n) {
        cold(2026,12,31,23,59,59);
        now=SECOND-rnd()%5000000;
        if (get(A)&0x80) continue;
        now+=244000; CHECK(get(0)==0x59);
    }
    (void)second_changed;
    return 0;
}

/* SET stops the updates and not the divider: the bytes stand, and the next
 * update after it comes at the old beat. SET clears UIE. */
static int set_bit(void)
{
    cold(2026,12,22,18,5,9);
    now=SECOND/4; put(B,Set|Uie|Aie|H24); CHECK(get(B)==(Set|Aie|H24));
    now=10*SECOND+SECOND/2; FACE("03 2026-12-22 18:05:09"); CHECK(get(C)==0);
    put(B,Uie|H24); CHECK(get(B)==(Uie|H24)); FACE("03 2026-12-22 18:05:09");
    now=11*SECOND-1; FACE("03 2026-12-22 18:05:09");
    now=11*SECOND;   FACE("03 2026-12-22 18:05:10");
    /* The mode bits convert nothing: the bytes are read in the new mode at the
     * next update. 19h is 25 in binary, and these bytes are a date in both. */
    cold(2026,8,11,10,5,19);
    put(B,Bin|H24); CHECK(get(0)==0x19 && get(4)==0x10 && get(7)==0x11);
    now=SECOND; CHECK(get(0)==0x1a && get(4)==0x10 && get(7)==0x11 && get(9)==0x26);
    return 0;
}

/* The firmware's SetTime (PcRtc.c: PcRtcSetTime), which holds the divider: the
 * first second lasts one half (data sheet, physical p. 13). */
static int firmware_sets_the_time(void)
{
    cold(2026,12,22,18,5,9);
    now=3*SECOND+123456789;
    const uint8_t b=get(B); put(B,(uint8_t)(b|Set));
    const uint8_t a=get(A); put(A,(uint8_t)(a|0x70)); CHECK(get(A)==0x76);
    put(Century,0x19); put(0,0x58); put(2,0x59); put(4,0x23); put(7,0x31); put(8,0x12); put(9,0x99);
    put(B,b);
    now+=5*SECOND; CHECK(get(0)==0x58);                      /* the divider is still held */
    put(A,a);
    const uint64_t released=now;
    now=released+SECOND/2-1;        CHECK(get(0)==0x58 && get(A)==0xa6);
    now=released+SECOND/2;          CHECK(get(0)==0x59 && get(A)==0x26);
    now=released+SECOND/2+SECOND-1; CHECK(get(0)==0x59);
    now=released+SECOND/2+SECOND;   CHECK(!strcmp(face()+3,"2000-01-01 00:00:00"));
    /* A rewrite of register A that does not hold the divider keeps the beat. */
    now+=SECOND/4; put(A,0x2f); now+=3*SECOND/4-1; CHECK(get(0)==0x00); ++now; CHECK(get(0)==0x01);
    /* Another time base: the clock stands. */
    put(A,0x06); now+=100*SECOND; CHECK(get(0)==0x01 && get(A)==0x06);
    return 0;
}

/* Single bytes written while the clock runs, as the firmware writes the
 * century, and a weekday that is not the date's. */
static int written_while_running(void)
{
    cold(2026,12,31,23,59,58);
    put(6,1); put(Century,0x19); now=SECOND; FACE("01 1926-12-31 23:59:59");
    now=2*SECOND; FACE("02 1927-01-01 00:00:00");
    put(6,0x07); now+=86400*SECOND; FACE("01 1927-01-02 00:00:00");
    put(6,0x55); now+=86400*SECOND; FACE("55 1927-01-03 00:00:00"); /* no weekday: left alone */
    put(0,0xd5); CHECK(get(0)==0x55);                                  /* bit 7 of the seconds is read-only */
    /* A century that is no number: the leap years of 20xx, and the byte repaired by the next update. */
    cold(2028,2,28,23,59,59); put(Century,0xff); now=SECOND; CHECK(!strcmp(face()+3,"2028-02-29 00:00:00"));
    return 0;
}

/* Bytes that are no date stand still and are kept; a date runs again. */
static int no_date(void)
{
    static const struct { uint8_t reg, value; } bad[]={{0,0x5a},{0,0x60},{2,0x60},{2,0xff},{4,0x24},{4,0x1a},{7,0},{7,0x32},{8,0},{8,0x13},{9,0xa0}};
    for (int i=0;i<(int)(sizeof bad/sizeof bad[0]);++i) {
        cold(2026,12,22,18,5,9);
        put(bad[i].reg,bad[i].value);
        now+=1000*SECOND;
        CHECK(get(bad[i].reg)==bad[i].value && (bad[i].reg==0 || get(0)==0x09) && (bad[i].reg==9 || get(9)==0x26));
        put(0,0x30); put(2,0x05); put(4,0x18); put(7,0x22); put(8,0x12); put(9,0x26);
        now+=SECOND; CHECK(get(0)==0x31);
    }
    cold(2027,2,28,0,0,0); put(7,0x29); now=5*SECOND; CHECK(get(0)==0 && get(7)==0x29);  /* 29 February of a common year */
    cold(2100,2,28,0,0,0); put(7,0x29); now=5*SECOND; CHECK(get(0)==0 && get(7)==0x29);  /* 2100 is one */
    cold(2000,2,28,0,0,0); put(7,0x29); now=5*SECOND; CHECK(get(0)==5 && get(7)==0x29);  /* 2000 is not */
    cold(2026,4,30,0,0,0); put(7,0x31); now=5*SECOND; CHECK(get(0)==0 && get(7)==0x31);
    cold(2026,12,22,18,5,9); put(B,0); put(4,0x13); now=5*SECOND; CHECK(get(0)==0x09);       /* 13 on a 12-hour face */
    put(4,0x80); now=8*SECOND; CHECK(get(0)==0x09 && get(4)==0x80);                         /* 0 PM */
    /* A board whose clock was never started has no date either, and says so with zeros. */
    { const StockPeiPorts fresh=STOCK_PEI_COLD(&ram);
      board=fresh; board.elapsed_ns=elapsed; now=0; cost=0;
      CHECK(q35_low_ram_bind(&ram,UINT64_C(0x163200000),Q35_LOW_DRAM_BYTES));
      now=5*SECOND; CHECK(get(0)==0 && get(7)==0 && get(8)==0 && get(A)==0x26 && get(B)==0x02 && get(D)==0x80); }
    return 0;
}

/* RC at RCRB +3400h: the upper bank at 72h/73h and 76h/77h, and the locks. */
static int upper_bank(void)
{
    static StockXapic apic;
    const uint64_t rc=UINT64_C(0xfed1f400);
    uint32_t v=0;
    #define RC_READS(want) (v=0xcafef00d, stock_pei_mmio(&board,&apic,rc,4,1,&v) && v==(want))
    #define RC_WRITE(x)    (v=(x), stock_pei_mmio(&board,&apic,rc,4,0,&v))
    v=0xcafef00d; CHECK(!stock_pei_mmio(&board,&apic,rc,4,1,&v) && v==0xcafef00d); /* the window is off */
    board.pci.rcba=UINT32_C(0xfed1c001);
    CHECK(RC_READS(0));
    CHECK(!stock_pei_mmio(&board,&apic,rc,1,1,&v) && !stock_pei_mmio(&board,&apic,rc+4,4,1,&v));
    put(0x39,0x11); put(0x20,0x22);
    CHECK(RC_WRITE(0xffffffe7) && RC_READS(0x04)); /* reserved bits are not kept */
    CHECK(get(0x20)==0x22);
    out(0x72,0xa0); CHECK(in(0x72)==0x20 && in(0x76)==0x20 && in(0x73)==0 && in(0x70)==0x20);
    out(0x73,0x33); out(0x76,0x39); out(0x77,0x44); out(0x72,0x0c); out(0x73,0x55);
    CHECK(in(0x77)==0x55 && in(0x73)==0x55); /* memory, not register C */
    CHECK(in(0x71)==0x22 && in(0x74)==0x20 && in(0x75)==0x22); /* the lower bank is as it was */
    out(0x72,0x20); CHECK(in(0x73)==0x33);
    CHECK(RC_WRITE(0) && in(0x73)==0x22 && in(0x72)==0x20); /* off: aliases again */
    CHECK(RC_WRITE(0x04) && in(0x73)==0x33);                /* and the bank kept its bytes */
    /* The locks: 38h to 3Fh of their bank, and no write takes them back. */
    CHECK(RC_WRITE(0x14) && RC_WRITE(0x04) && RC_READS(0x14));
    out(0x72,0x39); out(0x73,0x99); CHECK(in(0x73)==0 && board.ram->upper[0x39]==0x44);
    out(0x72,0x37); out(0x73,0x66); CHECK(in(0x73)==0x66);
    out(0x72,0x40); out(0x73,0x67); CHECK(in(0x73)==0x67);
    CHECK(get(0x39)==0x11);
    CHECK(RC_WRITE(0x08) && RC_READS(0x18));
    put(0x39,0x99); CHECK(get(0x39)==0 && board.ram->cmos[0x39]==0x11);
    put(0x37,0x68); put(0x40,0x69); CHECK(get(0x37)==0x68 && get(0x40)==0x69);
    #undef RC_READS
    #undef RC_WRITE
    return 0;
}

/* Registers C and D, the alarm bytes, and what is not the clock's. */
static int flags_and_memory(void)
{
    cold(2026,12,22,18,5,9);
    CHECK(get(C)==0 && get(D)==0x80);
    now=SECOND; CHECK(get(C)==0x10 && get(C)==0);
    now=2*SECOND; put(B,Uie|H24); CHECK(get(C)==0x90 && get(C)==0);
    put(C,0xff); put(D,0); CHECK(get(C)==0 && get(D)==0x80);
    FACE("03 2026-12-22 18:05:11"); /* and the clock is as it was */
    put(1,0x15); put(3,0xc0); put(5,0x07); now+=100*SECOND; CHECK(get(1)==0x15 && get(3)==0xc0 && get(5)==0x07);
    CHECK((get(C)&0x20)==0);
    /* The other bytes are memory; time does not touch them. */
    put(0x0e,0x5a); put(0x33,0xa5); put(0x7f,0x11); now+=100000*SECOND;
    CHECK(get(0x0e)==0x5a && get(0x33)==0xa5 && get(0x7f)==0x11 && get(0x31)==0);
    CHECK(get(0x8a)==0x26 && in(0x70)==0x8a); /* bit 7 is no part of the index */
    /* 72h to 77h are the same two registers: one index, one memory, one clock. */
    for (uint16_t port=0x72;port<0x78;port+=2) {
        out(port,0x8e); CHECK(in(port)==0x0e && in(0x70)==0x8e && in((uint16_t)(port+1))==0x5a);
        out((uint16_t)(port+1),(uint8_t)port); CHECK(get(0x0e)==port); put(0x0e,0x5a);
        out(port,D); CHECK(in((uint16_t)(port+1))==0x80);
        out(port,0); CHECK(in((uint16_t)(port+1))==get(0));
    }
    CHECK(!upper_bank());
    /* A wider access is its bytes, the lowest port first: index, then data. */
    uint32_t v=0x770e;
    CHECK(stock_pei_port(&board,0x70,2,0,&v) && get(0x0e)==0x77);
    CHECK(stock_pei_port(&board,0x70,2,1,&v) && v==0x770e);
    v=0x34203312; CHECK(stock_pei_port(&board,0x70,4,0,&v) && get(0x12)==0x33 && get(0x20)==0x34);
    out(0x70,0xa0); CHECK(stock_pei_port(&board,0x72,4,1,&v) && v==0x34203420);
    out(0x70,0x12); v=0x2055; CHECK(stock_pei_port(&board,0x71,2,0,&v) && in(0x70)==0x20 && get(0x12)==0x55);
    /* Out of the range, and a board without a clock source: refused, nothing changed. */
    v=0xcafef00d;
    out(0x70,0x12);
    CHECK(!stock_pei_port(&board,0x77,2,0,&v) && !stock_pei_port(&board,0x75,4,1,&v) && v==0xcafef00d && in(0x71)==0x55);
    out(0x70,0);
    board.elapsed_ns=0; CHECK(!stock_pei_port(&board,0x71,1,1,&v) && v==0xcafef00d);
    CHECK(!stock_pei_port(&board,0x70,2,0,&v) && v==0xcafef00d && ram.cmos_address==0);
    board.elapsed_ns=elapsed;
    /* Two boards have two clocks. */
    static Q35LowRam other;
    StockPeiPorts second=STOCK_PEI_COLD(&other); second.elapsed_ns=elapsed;
    const Q35RtcDate d={2030,6,15,12,0,0};
    CHECK(q35_low_ram_bind(&other,UINT64_C(0x263200000),Q35_LOW_DRAM_BYTES));
    q35_rtc_start(&other,&d);
    cold(2026,12,22,18,5,9);
    v=9; CHECK(stock_pei_port(&second,0x70,1,0,&v)); CHECK(stock_pei_port(&second,0x71,1,1,&v) && v==0x30);
    FACE("03 2026-12-22 18:05:09");
    return 0;
}

/* ---- the machine's chip ---- */
static struct {
    uint8_t index, b, d;
    int64_t unix_seconds;     /* the date at time 0 */
    uint64_t ns, step;        /* time, and what one access takes */
    int mode, uip_stuck, no_uip, absent, zero;
    int patch; uint8_t patched; /* an index that reads this value instead */
    unsigned accesses, selects_c, writes_71, dropped_bit7;
} chip;
static uint8_t chip_in(void *context, uint16_t port)
{
    uint8_t want[8];
    (void)context;
    ++chip.accesses; chip.ns+=chip.step;
    if (chip.absent) return 0xff;
    if (chip.zero) return 0;
    if (port==0x70) return chip.index;
    const uint8_t reg=chip.index&0x7f;
    const uint64_t in_second=chip.ns%SECOND;
    if (reg==chip.patch) return chip.patched;
    if (reg==A) return (uint8_t)(0x26|(chip.uip_stuck || (!chip.no_uip && in_second>=SECOND-244000-1984000) ? 0x80 : 0));
    if (reg==B) return chip.b;
    if (reg==D) return chip.d;
    if (!chip.no_uip && in_second>=SECOND-1984000) return 0xff; /* undefined during the update cycle */
    bytes_of(chip.unix_seconds+(int64_t)(chip.ns/SECOND),chip.mode,want);
    for (int i=0;i<7;++i) if (field[i]==reg) return want[i];
    return 0;
}
static void chip_out(void *context, uint16_t port, uint8_t value)
{
    (void)context;
    ++chip.accesses; chip.ns+=chip.step;
    if (port!=0x70) { ++chip.writes_71; return; }
    if ((chip.index&0x80)!=(value&0x80)) ++chip.dropped_bit7;
    if ((value&0x7f)==C) ++chip.selects_c;
    chip.index=value;
}
static const StockMachinePorts machine={0,chip_in,chip_out};
static StockMachineClock seen;
static Q35RtcDate got;
static void chip_cold(int64_t unix_seconds, int mode)
{
    memset(&chip,0,sizeof chip);
    chip.unix_seconds=unix_seconds; chip.mode=mode; chip.b=(uint8_t)mode; chip.d=0x80; chip.index=0x80; chip.step=1000; chip.patch=-1;
}
static const char *take(void) { memset(&seen,0xa5,sizeof seen); memset(&got,0xa5,sizeof got); return stock_machine_date(&machine,&seen,&got); }
static int is(const char *a, const char *b) { return a && !strcmp(a,b); }
static int clean(void) { return !chip.writes_71 && !chip.selects_c && !chip.dropped_bit7; }

static int machine_date(void)
{
    /* Any moment, any format, slow and fast ports: the date of one moment of
     * the reading, or, with ports so slow that no reading fits, none. */
    for (int n=0;n<200000;++n) {
        const int mode=(int)(rnd()%4)*2;
        chip_cold(INT64_C(946684800)+(int64_t)(rnd()%UINT64_C(3155760000)),mode); /* 2000 to 2099 */
        chip.ns=SECOND-rnd()%8000000; chip.step=100+rnd()%40000;
        const uint64_t begin=chip.ns/SECOND;
        CHECK(!take() && clean());
        const Q35RtcDate a=date_of(chip.unix_seconds+(int64_t)begin), z=date_of(chip.unix_seconds+(int64_t)(chip.ns/SECOND));
        CHECK((got.second==a.second && got.minute==a.minute && got.hour==a.hour && got.day==a.day && got.month==a.month && got.year==a.year) ||
              (got.second==z.second && got.minute==z.minute && got.hour==z.hour && got.day==z.day && got.month==z.month && got.year==z.year));
    }
    /* A chip that does not announce its update: the seconds tell. One access
     * takes 10 ms, so that the update falls between the bytes. */
    for (int n=0;n<2000;++n) {
        chip_cold(INT64_C(1798761599),H24); chip.no_uip=1; chip.step=10000000; chip.ns=(uint64_t)n*500000;
        const uint64_t begin=chip.ns/SECOND;
        CHECK(!take());
        const Q35RtcDate a=date_of(chip.unix_seconds+(int64_t)begin), z=date_of(chip.unix_seconds+(int64_t)(chip.ns/SECOND));
        CHECK((got.second==a.second && got.year==a.year && got.day==a.day) || (got.second==z.second && got.year==z.year && got.day==z.day));
    }
    /* Every way to have no date, each within its bound. */
    chip_cold(INT64_C(1798761599),H24); chip.uip_stuck=1;
    CHECK(is(take(),"UPDATE") && chip.accesses<=3*50000+100 && clean());
    chip_cold(INT64_C(1798761599),H24); chip.no_uip=1; chip.step=SECOND/3;
    CHECK(is(take(),"UPDATE") && chip.accesses<200 && clean());
    chip_cold(0,H24); chip.absent=1; CHECK(is(take(),"UPDATE") && chip.accesses<=3*50000+100);
    chip_cold(0,H24); chip.zero=1;   CHECK(is(take(),"BATTERY") && chip.accesses<200);
    chip_cold(INT64_C(1798761599),H24); chip.d=0; CHECK(is(take(),"BATTERY") && seen.d==0 && seen.reg[9]==0x26);
    static const struct { int reg; uint8_t value; } bad[]={{0,0x7f},{2,0x60},{4,0x24},{7,0},{7,0x32},{8,0x13},{8,0},{9,0xaa}};
    for (int i=0;i<(int)(sizeof bad/sizeof bad[0]);++i) {
        chip_cold(INT64_C(1798761599),H24); chip.patch=bad[i].reg; chip.patched=bad[i].value;
        CHECK(is(take(),"VALUE") && seen.reg[bad[i].reg]==bad[i].value && seen.b==H24);
    }
    /* A wrong weekday is not a wrong date: the guest gets the date's own. */
    chip_cold(INT64_C(1798761599),H24); chip.patch=6; chip.patched=0;
    CHECK(!take()); board.elapsed_ns=elapsed; now=0; cost=0;
    CHECK(q35_low_ram_bind(&ram,UINT64_C(0x163200000),Q35_LOW_DRAM_BYTES));
    { const StockPeiPorts fresh=STOCK_PEI_COLD(&ram); board=fresh; board.elapsed_ns=elapsed; }
    q35_rtc_start(&ram,&got); FACE("05 2026-12-31 23:59:59");
    return 0;
}

int main(void)
{
    CHECK(!turns());
    CHECK(!hours());
    CHECK(!against_the_library());
    CHECK(!update_in_progress());
    CHECK(!read_across_a_second());
    CHECK(!set_bit());
    CHECK(!firmware_sets_the_time());
    CHECK(!written_while_running());
    CHECK(!no_date());
    CHECK(!flags_and_memory());
    CHECK(!machine_date());
    puts("q35 rtc: PASS (calendar against the C library in four formats, update in progress, a reading across a second, SET, the divider, "
         "bytes written while it runs, bytes that are no date, flags and memory; one bounded reading of the machine's chip)");
    return 0;
}
