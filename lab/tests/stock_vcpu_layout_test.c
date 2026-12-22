/* Host check of the addresses the vCPU split binds (firmware/stock_vcpu.h).
 *
 * Before the split one pointer, `vmcb`, was the VMCB of the guest and the
 * base of the control arena, and every other page was derived from it where
 * it was used. Now stock_vcpu_cold_first() and stock_cpu_bind_first() bind
 * those pages once, into StockVcpu and StockCpu. This test builds both for
 * arbitrary arena bases and requires, for every expression the split
 * rewrote, the value the expression of the base revision had:
 *
 *   base revision (42549e3b)                        now
 *   stock_run_board:    vmcb                        v->vmcb
 *                       w01_table(vmcb,Code)        v->frame
 *   stock_switch_enter: (UINTN)vmcb                 (UINTN)vmcb, vmcb = v->vmcb
 *                       (UINT64 *)w01_page(vmcb,Code)       frame = v->frame
 *                       (UINTN)w01_page(vmcb,W01ExtHost)    (UINTN)cpu->ext_host
 *                       stock_cpu_banks(vmcb)       cpu->banks
 *   run_standalone_l2:  stock_cpu_banks(vmcb)       cpu->banks
 *                       w01_table(vmcb,Code)[2]     v->frame[2]
 *                       w01_page(vmcb,W01HostGdt)   cpu->host_gdt
 *                       w01_page(vmcb,HostSave)     cpu->hsave
 *
 * The page numbers are also compared with the numbers the base revision's
 * enumerations give (written out below), so a changed enumeration fails
 * too. The per-entry gate still derives the permission maps from the VMCB
 * address (stock_cpu_controls_ready, stock_switch_fp_ready); the test
 * states what that address is for the first vCPU.
 *
 * Addresses only: no page is read or written, so the bases need not be
 * memory. No SVM, MSR or VM.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_vcpu_layout_test.c
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <intrin.h>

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
typedef int8_t INT8;
typedef int32_t INT32;
typedef int64_t INT64;

/* The memory layout header reads CPUID and the MTRRs through two seams;
 * nothing here calls them. */
static void test_cpuid(int r[4], int leaf) { (void)leaf; r[0]=r[1]=r[2]=r[3]=0; }
static UINT64 test_rdmsr(UINT32 index) { (void)index; return 0; }
#define STOCK_NPT_RDMSR(index) test_rdmsr((UINT32)(index))
#define STOCK_NPT_CPUID(regs,leaf) test_cpuid(regs,leaf)

#include "../../firmware/fixed_vmcb.h"
#include "../../firmware/q35_low_ram.h"
#include "../../firmware/hv_sha256.h"
static Q35LowRam stock_ram;
#include "../../firmware/w01_memory.h"
#include "../../firmware/stock_cpu_exit.h"
#include "../../firmware/stock_vcpu.h"

static void stock_uart(const char *s) { (void)s; }
static void stock_uart_hex(UINT64 v) { (void)v; }

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d (arena %p): %s\n",__LINE__,(void *)arena,#e); return 1; } } while (0)

/* Page numbers of the control arena as the enumerations of the base
 * revision give them (fixed_vmcb.h, w01_memory.h at 42549e3b). */
enum { BaseVmcb=0, BaseHostSave=1, BaseHostGdt=3, BaseExtHost=4, BaseCode=6, BaseIopm=7, BaseMsrpm=10 };

static int check(UINT8 *arena)
{
    StockVcpu v;
    StockCpu cpu;
    UINT8 *vmcb=arena; /* the one name the base revision had for both */
    const UINTN page=4096;
    memset(&v,0xa5,sizeof v); memset(&cpu,0x5a,sizeof cpu);
    stock_vcpu_cold_first(&v,arena);
    stock_cpu_bind_first(&cpu,arena,2432,7);

    /* stock_run_board */
    CHECK(v.vmcb==vmcb);
    CHECK(v.frame==w01_table(vmcb,Code));
    /* stock_switch_enter: the four arguments of StockSwitch */
    CHECK((UINTN)v.vmcb==(UINTN)vmcb);
    CHECK(v.frame==(UINT64 *)w01_page(vmcb,Code));
    CHECK((UINTN)cpu.ext_host==(UINTN)w01_page(vmcb,W01ExtHost));
    CHECK(cpu.banks==stock_cpu_banks(vmcb));
    /* run_standalone_l2 */
    CHECK(&v.frame[2]==&w01_table(vmcb,Code)[2]);
    CHECK(cpu.host_gdt==w01_page(vmcb,W01HostGdt));
    CHECK(cpu.hsave==w01_page(vmcb,HostSave));
    CHECK(cpu.xstate_bytes==2432 && cpu.xcr0==7);

    /* the same pages by the numbers of the base revision */
    CHECK((UINTN)v.vmcb==(UINTN)arena+BaseVmcb*page);
    CHECK((UINTN)v.frame==(UINTN)arena+BaseCode*page);
    CHECK((UINTN)cpu.hsave==(UINTN)arena+BaseHostSave*page);
    CHECK((UINTN)cpu.host_gdt==(UINTN)arena+BaseHostGdt*page);
    CHECK((UINTN)cpu.ext_host==(UINTN)arena+BaseExtHost*page);
    /* the extended-state pair: host image, then the guest image one page on */
    CHECK((UINTN)cpu.banks==(UINTN)w01_page(vmcb,StockHostX));
    CHECK((UINTN)&cpu.banks->guest==(UINTN)w01_page(vmcb,StockGuestX) && StockGuestX==StockHostX+1);

    /* the permission maps the per-entry gate compares, from the VMCB address */
    CHECK((UINTN)v.vmcb+Iopm*EFI_PAGE_SIZE==(UINTN)arena+BaseIopm*page);
    CHECK((UINTN)v.vmcb+Msrpm*EFI_PAGE_SIZE==(UINTN)arena+BaseMsrpm*page);
    CHECK((UINTN)w01_page(v.vmcb,Msrpm)==(UINTN)arena+BaseMsrpm*page);

    /* six different pages, none of them a permission map */
    { const UINTN p[6]={(UINTN)v.vmcb,(UINTN)v.frame,(UINTN)cpu.hsave,(UINTN)cpu.host_gdt,(UINTN)cpu.ext_host,(UINTN)cpu.banks};
      for (unsigned i=0;i<6;++i) {
          CHECK(!(p[i]&(page-1)));
          CHECK(p[i]<(UINTN)arena+BaseIopm*page || p[i]>=(UINTN)arena+(BaseMsrpm+2)*page);
          for (unsigned j=i+1;j<6;++j) CHECK(p[i]!=p[j]);
      } }

    /* what the exit owners and the profile record is storage of this record */
#define INSIDE(m) CHECK((UINTN)&v.m>=(UINTN)&v && (UINTN)&v.m+sizeof v.m<=(UINTN)&v+sizeof v)
    INSIDE(last_ep); INSIDE(rep); INSIDE(mmio); INSIDE(port); INSIDE(lazy);
#if HV_WITH_EXIT_PROFILE
    INSIDE(xprof);
#endif
#undef INSIDE
    return 0;
}

int main(void)
{
    static const UINT64 fixed[]={0x1000,0x100000,0x7fe00000,0x100000000ull,0x23456789a000ull,0x7ffffff00000ull};
    UINT64 x=0x9e3779b97f4a7c15ull;
    unsigned n=0;
    for (unsigned i=0;i<sizeof fixed/sizeof fixed[0];++i,++n) if (check((UINT8 *)(UINTN)fixed[i])) return 1;
    for (unsigned i=0;i<4096;++i,++n) { /* xorshift64: arbitrary page-aligned bases below 2^47 */
        x^=x<<13; x^=x>>7; x^=x<<17;
        if (check((UINT8 *)(UINTN)((x&0x7fffffffffffull&~0xfffull)+0x1000))) return 1;
    }
    printf("stock vcpu layout: PASS (%u arena bases; VMCB, register frame, host save area, host GDT, host VMSAVE page and the XSAVE pair are the pages the base revision derived)\n",n);
    return 0;
}
