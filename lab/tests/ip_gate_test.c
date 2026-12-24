/* Host test of firmware/ip_gate.h: one good VMCB, and each rule broken alone. The
 * offsets and bits are written here from AMD APM vol. 2 (24593 Rev. 3.46), physical
 * pp. 1241-1245 and 1249, not taken from the header.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_gate_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_gate.h"

static __declspec(align(4096)) uint8_t vmcb[4096], kept[4096];
static void put(unsigned at, uint32_t v) { memcpy(vmcb+at,&v,4); }

static void good(void)
{
    memset(vmcb,0,sizeof vmcb);
    put(0x00c,1u<<28|1u<<31);       /* MSR_PROT, shutdown */
    put(0x010,1);                   /* VMRUN */
    put(0x058,1);                   /* ASID */
    put(0x090,1);                   /* NP_ENABLE */
    put(0x4d0,1u<<12|1u<<10|1u<<8); /* SVME, LMA, LME */
}

enum { Nxe=1u<<11 };
static const struct { int line; unsigned at; uint32_t value; uint64_t efer; const char *name; } broken[]={
    {__LINE__,0x060,1u<<24,Nxe,"ENTRY INTR MASKING"},
    {__LINE__,0x060,1u<<8,Nxe,"ENTRY VIRTUAL INTERRUPT"},
    {__LINE__,0x060,1u<<9,Nxe,"ENTRY INTERRUPT CONTROL"},
    {__LINE__,0x060,1u<<26,Nxe,"ENTRY INTERRUPT CONTROL"},
    {__LINE__,0x060,1u<<31,Nxe,"ENTRY INTERRUPT CONTROL"},
    {__LINE__,0x064,0x30,Nxe,"ENTRY INTERRUPT CONTROL"},
    {__LINE__,0x00c,1u<<0|1u<<28|1u<<31,Nxe,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,0x00c,1u<<1|1u<<28|1u<<31,Nxe,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,0x00c,1u<<2|1u<<28|1u<<31,Nxe,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,0x00c,1u<<3|1u<<28|1u<<31,Nxe,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,0x00c,1u<<31,Nxe,"ENTRY MSR INTERCEPT"},
    {__LINE__,0x00c,1u<<28,Nxe,"ENTRY SHUTDOWN INTERCEPT"},
    {__LINE__,0x010,0xfffffffeu,Nxe,"ENTRY VMRUN INTERCEPT"},
    {__LINE__,0x058,0,Nxe,"ENTRY ASID"},
    {__LINE__,0x4d0,1u<<10|1u<<8,Nxe,"ENTRY SVME"},
    {__LINE__,0x090,0xfffffffeu,Nxe,"ENTRY NESTED PAGING"},
    {__LINE__,0x058,1,~(uint64_t)Nxe,"ENTRY HOST NXE"},
};

/* Several processors: NMI and #SX exit, and still nothing else from outside. */
static const struct { int line; uint32_t at8, atc; const char *name; } several[]={
    {__LINE__,1u<<30,1u<<1|1u<<28|1u<<31,0},
    {__LINE__,1u<<30,1u<<28|1u<<31,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,1u<<30,1u<<0|1u<<1|1u<<28|1u<<31,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,1u<<30,1u<<2|1u<<1|1u<<28|1u<<31,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,1u<<30,1u<<3|1u<<1|1u<<28|1u<<31,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,~(1u<<30),1u<<1|1u<<28|1u<<31,"ENTRY SX INTERCEPT"},
};

/* The entry that resumes a hidden breakpoint: INTR may exit with RF (bit 16) and IF (bit 9). */
static const struct { int line; uint32_t intercepts, rflags; int several, resumes; const char *name; } resumed[]={
    {__LINE__,1u<<0,1u<<16|1u<<9,0,1,0},
    {__LINE__,1u<<0|1u<<1,1u<<16|1u<<9,1,1,0},
    {__LINE__,0,1u<<16|1u<<9,0,1,0},
    {__LINE__,1u<<0,1u<<16|1u<<9,0,0,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,1u<<0,1u<<9,0,1,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,1u<<0,1u<<16,0,1,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,1u<<0|1u<<2,1u<<16|1u<<9,0,1,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,1u<<0|1u<<1,1u<<16|1u<<9,0,1,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,1u<<0,1u<<16|1u<<9,1,1,"ENTRY INTERRUPT INTERCEPT"},
};

/* A processor that listens: 1 waits for INTR (00Ch bit 0), 2 for its virtual interrupt (060h bit 8,
 * ignoring the TPR by bit 20) with its intercept (00Ch bit 4). Neither step may have what is the
 * other's, and nobody may have either who does not listen. */
static const struct { int line; uint32_t intercepts, interrupt, rflags; int resumes, listens; const char *name; } listening[]={
    {__LINE__,1u<<0,0,0,0,1,0},
    {__LINE__,1u<<0,0x0f,0,0,1,0},
    {__LINE__,1u<<0,0,1u<<16|1u<<9,1,1,0},
    {__LINE__,0,0,0,0,1,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,0,0,1u<<16|1u<<9,1,1,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,1u<<0|1u<<4,0,0,0,1,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,1u<<0|1u<<4,1u<<8|1u<<20,0,0,1,"ENTRY VIRTUAL INTERRUPT"},
    {__LINE__,1u<<4,1u<<8|1u<<20,0,0,2,0},
    {__LINE__,1u<<4,1u<<8|1u<<20|0x0f,0,0,2,0},
    {__LINE__,1u<<0|1u<<4,1u<<8|1u<<20,1u<<16|1u<<9,1,2,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,1u<<0|1u<<4,1u<<8|1u<<20,0,0,2,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,0,1u<<8|1u<<20,0,0,2,"ENTRY VIRTUAL INTERRUPT"},
    {__LINE__,1u<<4,1u<<8,0,0,2,"ENTRY INTERRUPT CONTROL"},
    {__LINE__,1u<<4,0,0,0,2,"ENTRY INTERRUPT CONTROL"},
    {__LINE__,1u<<4,1u<<8|1u<<20|1u<<9,0,0,2,"ENTRY INTERRUPT CONTROL"},
    {__LINE__,1u<<4,1u<<8|1u<<20,0,0,0,"ENTRY VIRTUAL INTERRUPT"},
    {__LINE__,1u<<4,0,0,0,0,"ENTRY INTERRUPT INTERCEPT"},
    {__LINE__,0,1u<<20,0,0,0,"ENTRY INTERRUPT CONTROL"},
};

int main(void)
{
    good();
    memcpy(kept,vmcb,sizeof vmcb);
    if (ip_entry_gate(vmcb,Nxe,0,0,0) || memcmp(vmcb,kept,sizeof vmcb)) { printf("line %d: failed: a good VMCB\n",__LINE__); return 1; }
    put(0x060,0x0f); /* V_TPR is the guest's CR8 and may hold anything */
    if (ip_entry_gate(vmcb,Nxe,0,0,0)) { printf("line %d: failed: V_TPR\n",__LINE__); return 1; }
    for (unsigned i=0;i<sizeof broken/sizeof broken[0];++i) {
        good();
        put(broken[i].at,broken[i].value);
        const char *got=ip_entry_gate(vmcb,broken[i].efer,0,0,0);
        if (!got || strcmp(got,broken[i].name)) { printf("line %d: failed: %s\n",broken[i].line,got?got:"entered"); return 1; }
    }
    for (unsigned i=0;i<sizeof several/sizeof several[0];++i) {
        good();
        put(0x008,several[i].at8);
        put(0x00c,several[i].atc);
        const char *got=ip_entry_gate(vmcb,Nxe,1,0,0), *want=several[i].name;
        if (got && want ? strcmp(got,want)!=0 : got!=want) {
            printf("line %d: failed: several processors: %s\n",several[i].line,got?got:"entered");
            return 1;
        }
    }
    for (unsigned i=0;i<sizeof resumed/sizeof resumed[0];++i) {
        good();
        put(0x008,1u<<30);
        put(0x00c,resumed[i].intercepts|1u<<28|1u<<31);
        put(0x570,resumed[i].rflags);
        const char *got=ip_entry_gate(vmcb,Nxe,resumed[i].several,resumed[i].resumes,0), *want=resumed[i].name;
        if (got && want ? strcmp(got,want)!=0 : got!=want) {
            printf("line %d: failed: resumed: %s\n",resumed[i].line,got?got:"entered");
            return 1;
        }
    }
    for (unsigned i=0;i<sizeof listening/sizeof listening[0];++i) for (int more=0;more<2;++more) {
        good();
        put(0x008,1u<<30);
        put(0x00c,listening[i].intercepts|(more?1u<<1:0)|1u<<28|1u<<31);
        put(0x060,listening[i].interrupt);
        put(0x570,listening[i].rflags);
        const char *got=ip_entry_gate(vmcb,Nxe,more,listening[i].resumes,(IpListen)listening[i].listens), *want=listening[i].name;
        if (got && want ? strcmp(got,want)!=0 : got!=want) {
            printf("line %d: failed: listening: %s\n",listening[i].line,got?got:"entered");
            return 1;
        }
    }
    puts("ip_gate: the good VMCB passes, each broken rule is named");
    return 0;
}
