/* Host check of the board clock (firmware/stock_clock.h). The firmware's own
 * functions run; only the two instructions under them are scripted: the MSR
 * read returns the reading the test chose for the calling processor, and
 * CPUID returns the hypervisor leaves the test chose.
 *
 *  - availability: each of the three CPUID conditions, at its boundary;
 *  - written steps on three processors: offsets, a stalled, a backward and a
 *    stepping reading; value, floor, count and largest lag after each;
 *  - both stops at their boundary and not one below, leaving the records as
 *    they were;
 *  - generated runs with 1 to 255 processors against a second account of
 *    the rules kept here;
 *  - one processor against the run loop's arithmetic as it was before this
 *    module (copied below), with values, stops and both conversions;
 *  - the header's text names the MSR once, in the one read.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_clock_test.c */
#define _CRT_SECURE_NO_WARNINGS /* fopen */
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

/* ---- the scripted processor ---- */
static uint64_t source_reading;        /* what the next MSR read returns */
static unsigned long source_reads, source_wrong_msr;
static uint64_t source_msr(unsigned long index)
{
    ++source_reads;
    if (index!=0x40000020ul) ++source_wrong_msr;
    return source_reading;
}
static struct { uint32_t max_leaf, interface_id, privileges; } leaves;
static void source_cpuid(int r[4], int leaf)
{
    /* every register a condition does not name is all ones */
    r[0]=r[1]=r[2]=r[3]=-1;
    if (leaf==0x40000000) r[0]=(int)leaves.max_leaf;
    else if (leaf==0x40000001) r[0]=(int)leaves.interface_id;
    else if (leaf==0x40000003) r[0]=(int)leaves.privileges;
    else r[0]=r[1]=r[2]=r[3]=0;
}
#define __readmsr(index) source_msr((unsigned long)(index))
#define __cpuid(regs,leaf) source_cpuid((regs),(int)(leaf))
#include "../../firmware/stock_clock.h"
#include "../../firmware/stock_xapic.h" /* stock_apic_advance: the halted poll's second check */

#define BOUND (UINT64_MAX/100) /* most ticks past the epoch that do not stop */

static const char *sample(StockBoardClock *board, StockCpuClock *cpu, uint64_t reading)
{
    source_reading=reading;
    return stock_clock_sample(board,cpu);
}
static int stopped(const char *stop) { return stop && !strcmp(stop,"REFERENCE CLOCK"); }
static int board_is(const StockBoardClock *b, uint64_t epoch, uint64_t floor, uint64_t clamped, uint64_t max_lag)
{
    return b->epoch==epoch && b->floor==floor && b->clamped==clamped && b->max_lag==max_lag;
}
/** A sample that must stop and change neither record. */
static int refused(StockBoardClock *board, StockCpuClock *cpu, uint64_t reading)
{
    const StockBoardClock board_before=*board;
    const StockCpuClock cpu_before=*cpu;
    return stopped(sample(board,cpu,reading)) && !memcmp(board,&board_before,sizeof *board) &&
           cpu->last_raw==cpu_before.last_raw;
}

/* ---- availability ---- */
static int available(uint32_t max_leaf, uint32_t interface_id, uint32_t privileges)
{
    leaves.max_leaf=max_leaf; leaves.interface_id=interface_id; leaves.privileges=privileges;
    return stock_clock_available();
}
static int check_available(void)
{
    const uint32_t hv1=0x31237648u;
    CHECK(available(0x40000003u,hv1,2));
    CHECK(available(0x4000000cu,hv1,0xffffffffu));
    CHECK(available(0x80000000u,hv1,2));   /* the leaf number is unsigned */
    CHECK(!available(0x40000002u,hv1,2));
    CHECK(!available(0,hv1,2));
    CHECK(!available(0x40000003u,hv1+1,2));
    CHECK(!available(0x40000003u,0,2));
    CHECK(!available(0x40000003u,hv1,0));
    CHECK(!available(0x40000003u,hv1,~2u)); /* every privilege but the counter's */
    return 0;
}

/* ---- written steps ---- */
static int check_steps(void)
{
    StockBoardClock board;
    StockCpuClock bsp={0}, ap1={0}, ap2={0};
    memset(&board,0xa5,sizeof board); /* start writes every field */
    source_reading=1000;
    source_reads=0;
    stock_clock_start(&board,&bsp);
    CHECK(source_reads==1 && board_is(&board,1000,1000,0,0) && bsp.last_raw==1000);
    CHECK(stock_clock_elapsed_ns(&board)==0 && stock_clock_tsc_base(&board)==0);
    /* the starter's first reading is already held against the epoch */
    CHECK(refused(&board,&bsp,999));
    CHECK(source_reads==2);

    /* a processor behind by more than the whole board time: below the epoch */
    CHECK(!sample(&board,&ap1,400));
    CHECK(source_reads==3 && board_is(&board,1000,1000,1,600) && ap1.last_raw==400);
    /* stalled: the same reading again is no stop, it is another lag */
    CHECK(!sample(&board,&ap1,400));
    CHECK(board_is(&board,1000,1000,2,600) && ap1.last_raw==400);
    CHECK(refused(&board,&ap1,399));
    /* one processor's count does not bind another */
    CHECK(!sample(&board,&bsp,1000));
    CHECK(board_is(&board,1000,1000,2,600)); /* equal to the floor is no lag */
    CHECK(!sample(&board,&bsp,2000));
    CHECK(board_is(&board,1000,2000,2,600));
    CHECK(stock_clock_elapsed_ns(&board)==100000 && stock_clock_tsc_base(&board)==25000);

    CHECK(!sample(&board,&ap1,1990));       /* smaller lag: counted, largest stays */
    CHECK(board_is(&board,1000,2000,3,600) && ap1.last_raw==1990);
    CHECK(stock_clock_elapsed_ns(&board)==100000); /* the value handed out, not the reading */
    CHECK(!sample(&board,&ap1,1999));
    CHECK(board_is(&board,1000,2000,4,600));
    CHECK(!sample(&board,&ap1,2000));
    CHECK(board_is(&board,1000,2000,4,600));
    CHECK(!sample(&board,&ap2,1));          /* a new largest lag */
    CHECK(board_is(&board,1000,2000,5,1999));
    /* stepping: a jump moves the floor with it and the others lag by it */
    CHECK(!sample(&board,&ap2,UINT64_C(5000000000)));
    CHECK(board_is(&board,1000,UINT64_C(5000000000),5,1999));
    CHECK(!sample(&board,&bsp,2001));
    CHECK(board_is(&board,1000,UINT64_C(5000000000),6,UINT64_C(5000000000)-2001));
    CHECK(refused(&board,&ap2,UINT64_C(4999999999)));
    CHECK(refused(&board,&ap2,0));
    CHECK(!source_wrong_msr);
    return 0;
}

/* ---- the bound ---- */
static int check_bound(void)
{
    const uint64_t epoch=777;
    StockBoardClock board;
    StockCpuClock bsp={0}, ap={0};
    source_reading=epoch;
    stock_clock_start(&board,&bsp);
    CHECK(refused(&board,&bsp,epoch+BOUND+1));
    CHECK(refused(&board,&ap,epoch+BOUND+1));
    CHECK(refused(&board,&bsp,UINT64_MAX));
    CHECK(!sample(&board,&bsp,epoch+BOUND));
    CHECK(board.floor==epoch+BOUND && stock_clock_elapsed_ns(&board)==BOUND*100);
    CHECK(refused(&board,&bsp,epoch+BOUND+1));
    /* the bound is on the value handed out: a late processor below the epoch
     * takes the floor and does not stop */
    CHECK(!sample(&board,&ap,epoch-1));
    CHECK(board.floor==epoch+BOUND && board.clamped==1 && board.max_lag==BOUND+1);
    return 0;
}

/* ---- generated runs ---- */
static uint64_t seed=UINT64_C(0x9e3779b97f4a7c15);
static uint64_t next_random(void)
{
    seed^=seed<<13; seed^=seed>>7; seed^=seed<<17;
    return seed;
}
/** Several processors read one running count through their own offsets; some
 * readings stall, step far ahead or fall behind the processor's last one. */
static int check_processors(unsigned count, unsigned readings)
{
    static StockCpuClock cpu[255];
    static uint64_t offset[255], last[255];
    static unsigned char seen[255];
    StockBoardClock board;
    uint64_t count_now=UINT64_C(1000000), epoch, largest, clamped=0, max_lag=0, handed;
    unsigned long stops=0, clamps=0;
    memset(cpu,0,sizeof cpu); memset(last,0,sizeof last); memset(seen,0,sizeof seen);
    for (unsigned i=0;i<count;++i) offset[i]=next_random()%2000;
    offset[0]=1000;
    source_reading=count_now+offset[0];
    stock_clock_start(&board,&cpu[0]);
    epoch=largest=handed=last[0]=source_reading; seen[0]=1;
    for (unsigned n=0;n<readings;++n) {
        const unsigned who=(unsigned)(next_random()%count);
        const uint64_t kind=next_random()%64;
        if (kind<8) ;                                   /* the count stands still */
        else if (kind==8) count_now+=UINT64_C(10000000);
        else count_now+=next_random()%300;
        uint64_t reading=count_now+offset[who];
        if (kind==9 && seen[who]) reading=last[who]-1;  /* backwards on this processor */
        const int must_stop=reading<last[who];
        const char *stop=sample(&board,&cpu[who],reading);
        CHECK(must_stop ? stopped(stop) : !stop);
        if (must_stop) ++stops;
        else {
            last[who]=reading; seen[who]=1;
            if (reading<largest) { ++clamped; ++clamps; if (largest-reading>max_lag) max_lag=largest-reading; }
            else largest=reading;
        }
        CHECK(board.floor>=handed);                     /* never below an earlier value, whoever got it */
        handed=board.floor;
        CHECK(board_is(&board,epoch,largest,clamped,max_lag));
        CHECK(cpu[who].last_raw==last[who]);
        CHECK(stock_clock_elapsed_ns(&board)==(largest-epoch)*100 && stock_clock_tsc_base(&board)==(largest-epoch)*25);
    }
    CHECK(stops);
    CHECK(count==1 ? !clamps : clamps!=0);
    return 0;
}

/* ---- one processor against the arithmetic before this module ---- */
/* Copied from the run loop: stock_board_cold() takes start and last from one
 * reading; step 5 of stock_run_vcpu() stops or takes the reading as last;
 * stock_elapsed_ns() and stock_tsc_base() convert the difference. */
typedef struct { uint64_t start_clock, last_clock; } Before;
static const char *before_step5(Before *board, uint64_t now)
{
    if (now<board->last_clock || now-board->start_clock>~0ull/100) return "REFERENCE CLOCK";
    board->last_clock=now;
    return 0;
}
static int check_one_processor(void)
{
    unsigned long readings=0, stops=0, at_bound=0, past_bound=0, stalled=0, one_back=0;
    for (unsigned run=0;readings<200000;++run) {
        const uint64_t epoch= run%4==0 ? 0 : run%4==1 ? UINT64_MAX-next_random()%1000 :
                              run%4==2 ? next_random() : next_random()%UINT64_C(100000000);
        StockBoardClock board;
        StockCpuClock cpu={0};
        Before old={epoch,epoch};
        source_reading=epoch;
        stock_clock_start(&board,&cpu);
        for (unsigned n=0;n<2000;++n) {
            const uint64_t last=old.last_clock, kind=next_random()%256;
            uint64_t now;
            if (kind<48) now=last;
            else if (kind==48) now=last-1;
            else if (kind==49) now=epoch+BOUND;
            else if (kind==50) now=epoch+BOUND+1;
            else if (kind==51) now=next_random();
            else if (kind==52) now=next_random()&1 ? 0 : UINT64_MAX;
            else if (kind==53) now=epoch-1;
            else if (kind<60) now=last+next_random()%UINT64_C(1000000000000);
            else now=last+next_random()%500;
            const char *was=before_step5(&old,now);
            const char *is=sample(&board,&cpu,now);
            ++readings;
            stalled+=now==last;
            one_back+=now==last-1;
            at_bound+=!was && now-epoch==BOUND;
            past_bound+=was && now>=last && now-epoch==BOUND+1;
            CHECK(!was==!is && (!was || !strcmp(was,is)));
            CHECK(board.epoch==old.start_clock && board.floor==old.last_clock && cpu.last_raw==old.last_clock);
            CHECK(!board.clamped && !board.max_lag);
            CHECK(stock_clock_elapsed_ns(&board)==(old.last_clock-old.start_clock)*100);
            CHECK(stock_clock_tsc_base(&board)==(old.last_clock-old.start_clock)*25ull);
            if (was) { ++stops; break; } /* the run is over */
        }
    }
    CHECK(readings>=100000 && stops>100 && at_bound>10 && past_bound>10 && stalled>100 && one_back>100);
    return 0;
}

/* The halted vCPU's poll, stock_handle_hlt(), before this module: it stops as
 * "REFERENCE CLOCK" below the epoch only, takes any other reading as last, and
 * relies on stock_apic_advance() to refuse a time behind the xAPIC's, which is
 * that of the latest sample. */
static const char *before_poll(Before *board, StockXapic *apic, uint64_t now)
{
    if (now<board->start_clock) return "REFERENCE CLOCK";
    board->last_clock=now;
    if (!stock_apic_advance(apic,(now-board->start_clock)*100)) return "GUEST HLT";
    return 0;
}
/** For readings inside the bound of a sample the poll stopped at the same ones.
 * A reading behind the latest one but not behind the epoch was named
 * "GUEST HLT" there and is "REFERENCE CLOCK" from a sample. Past the bound the
 * poll's product wrapped and it could go on, where the sample stops; no case
 * here runs the poll that far. */
static int check_halted_poll(void)
{
    enum { epoch=5000 };
    static const struct { uint64_t reading; const char *before; } last[]={
        {epoch+99,"GUEST HLT"}, {epoch,"GUEST HLT"}, {epoch-1,"REFERENCE CLOCK"} };
    for (unsigned i=0;i<sizeof last/sizeof last[0];++i) {
        StockBoardClock board;
        StockCpuClock cpu={0};
        Before old={epoch,epoch};
        StockXapic apic=STOCK_XAPIC_COLD;
        source_reading=epoch;
        stock_clock_start(&board,&cpu);
        for (uint64_t now=epoch;now<=epoch+100;now+=50) {
            CHECK(!before_poll(&old,&apic,now) && !sample(&board,&cpu,now));
            CHECK(stock_clock_elapsed_ns(&board)==(old.last_clock-old.start_clock)*100);
        }
        const char *was=before_poll(&old,&apic,last[i].reading);
        CHECK(was && !strcmp(was,last[i].before));
        CHECK(stopped(sample(&board,&cpu,last[i].reading)));
    }
    return 0;
}

/* ---- the header's text ---- */
static unsigned occurrences(const char *text, const char *what)
{
    unsigned n=0;
    for (const char *at=strstr(text,what);at;at=strstr(at+1,what)) ++n;
    return n;
}
static int check_source(void)
{
    static const char tail[]="../../firmware/stock_clock.h";
    static char path[1024], text[1<<16];
    size_t dir=strlen(__FILE__);
    while (dir && __FILE__[dir-1]!='/' && __FILE__[dir-1]!='\\') --dir;
    CHECK(dir+sizeof tail<=sizeof path);
    memcpy(path,__FILE__,dir); memcpy(path+dir,tail,sizeof tail);
    FILE *f=fopen(path,"rb");
    CHECK(f);
    size_t used=0;
    for (int c;(c=fgetc(f))!=EOF;) {
        if (c=='_' || c=='\'') continue; /* 4000_0020h is the same number */
        CHECK(used+1<sizeof text);
        text[used++]=(char)c;
    }
    fclose(f);
    CHECK(occurrences(text,"40000020")==1 && !occurrences(text,"1073741856"));
    CHECK(occurrences(text,"readmsr(")==1);
    CHECK(occurrences(text,"return readmsr(0x40000020);")==1); /* underscores dropped above */
    return 0;
}

int main(void)
{
    if (check_available() || check_steps() || check_bound()) return 1;
    static const unsigned processors[]={1,2,3,8,64,255};
    for (unsigned i=0;i<sizeof processors/sizeof processors[0];++i)
        if (check_processors(processors[i],100000)) { fprintf(stderr,"with %u processors\n",processors[i]); return 1; }
    if (check_one_processor() || check_halted_poll() || check_source()) return 1;
    CHECK(!source_wrong_msr);
    puts("stock clock: PASS (CPUID conditions, clamp, count and largest lag across processors, both stops at their boundary, one processor equal to the earlier arithmetic, one MSR read in the header)");
    return 0;
}
