/* Host check of the first processor's way in and out of the board
 * (firmware/stock_uefi.h, run_standalone_l2 with HV_STOCK_SMP = 2): admission,
 * the cold board, one run of the loop and the restore of the host's state.
 *
 * The function runs as it is. CPUID, control registers, MSR writes, CLGI and
 * STGI are replaced here by a machine that is admitted, and every write of
 * host state is logged in order. Bring-up is refused (stock_smp_join_test.c
 * and stock_run_join_test.c have it), so the board has one vCPU; that VM_CR
 * was changed before the refusal is set by hand. No guest instruction runs:
 * the first entry ends in INVALID VMCB.
 *
 * With /DHV_FORCED_EXIT=1 one other case runs: the first processor's setup of
 * the forced exit is refused, and the processors that hold for the join are
 * released. An accepted setup needs a local APIC and is not tested here.
 *
 * Needs the staged build inputs (see the harness) and the pinned firmware
 * under build\w01. From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_run_launch_test.c
 */
#define _CRT_SECURE_NO_WARNINGS
#define HV_STOCK_SMP 2
#include <Uefi.h>
#include <intrin.h>

/* ---- the machine ---- */
enum { Stgi=1, Clgi, WriteMsr };
static struct { int kind; unsigned index; UINT64 value; } host_log[64];
static unsigned logged_writes;
static void note(int kind, unsigned index, UINT64 value)
{
    if (logged_writes<64) { host_log[logged_writes].kind=kind; host_log[logged_writes].index=index; host_log[logged_writes].value=value; }
    ++logged_writes;
}
static void machine_cpuid(int r[4], unsigned leaf)
{
    r[0]=r[1]=r[2]=r[3]=0;
    switch (leaf) {
    case 0: r[0]=0x10; r[1]=0x68747541; r[3]=0x69746e65; r[2]=0x444d4163; break; /* AuthenticAMD */
    case 1: r[2]=(int)((1u<<31)|(3u<<26)); r[3]=(int)0xffffffff; break;
    case 7: r[2]=1<<22; break;
    case 0xd: r[0]=7; r[1]=832; break;
    case 0x40000000u: r[0]=0x40000010; r[1]=0x61774d56; r[2]=0x4d566572; r[3]=0x65726177; break; /* VMwareVMware */
    case 0x40000001u: r[0]=0x31237648; break;
    case 0x40000003u: r[0]=2; break;
    case 0x80000000u: r[0]=(int)0x8000000au; break;
    case 0x80000001u: r[2]=4; r[3]=(int)0xffffffff; break;
    case 0x80000008u: r[0]=48; r[1]=4; break;
    case 0x8000000au: r[0]=1; r[1]=8; r[3]=0x89; break;
    default: break;
    }
}
#define __cpuid(r,leaf) machine_cpuid((r),(unsigned)(leaf))
#define __cpuidex(r,leaf,subleaf) machine_cpuid((r),(unsigned)(leaf))
#define __writemsr(index,value) note(WriteMsr,(unsigned)(index),(UINT64)(value))
#define __svm_clgi() note(Clgi,0,0)
#define __svm_stgi() note(Stgi,0,0)
#define __readeflags() ((UINT64)2)
#define __readcr2() ((UINT64)0)
#define __readcr3() ((UINT64)0x1000)
#define __writecr2(value) ((void)(value))
#define __writecr4(value) ((void)(value))
#define __readdr(index) ((UINT64)0)
#define __writedr(index,value) ((void)(value))
#define _xsetbv(index,value) ((void)(value))
#include "stock_vcpu_harness.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static _Alignas(4096) UINT8 reservation[(size_t)StandaloneGuestPages*W01Page];
enum { OldHsave=0x1234000, OldVmCr=8 };
#if HV_FORCED_EXIT
static unsigned apic_base_reads;
static StockSmpCpu others[3];
/* The APIC base is read by the admission (w01_host_ready), by the bring-up and
 * then by the setup of the forced exit. Before that third reading a bring-up
 * that is not refused has left its processors: here slot 1 was not admitted and
 * slot 2 holds for the join. The local APIC reads as switched off, so the setup
 * is refused before it touches anything. */
static UINT64 third_reading(void)
{
    others[1].state=others[2].state=StockSmpDone;
    others[1].verdict=StockSmpSvmDisabled; others[2].verdict=StockSmpAdmitted; others[2].pass=TRUE;
    stock_smp.cpu=others; stock_smp.cpus=3;
    return 0xfee00100u;
}
#endif
static UINT64 at_msr(unsigned index)
{
#if HV_FORCED_EXIT
    if (index==0x1b && ++apic_base_reads==3) return third_reading();
#endif
    return index==0x1b ? 0xfee00900u : index==MSR_HSAVE ? OldHsave : 0;
}
static int read_flash(const char *path, UINT8 *to, size_t bytes)
{
    FILE *f=fopen(path,"rb");
    if (!f) return 0;
    const size_t got=fread(to,1,bytes,f);
    fclose(f);
    return got==bytes;
}
/* Position of the last logged write of this kind and register; 64: none. */
static unsigned last(int kind, unsigned index)
{
    for (unsigned i=logged_writes<64?logged_writes:64;i--;) if (host_log[i].kind==kind && host_log[i].index==index) return i;
    return 64;
}

/* One launch. VM_CR was changed by the bring-up or not. */
static const char *launch(BOOLEAN vm_cr_changed)
{
    memset(&stock_smp,0,sizeof stock_smp);
    stock_smp.refusal="REFUSED BY THE TEST"; stock_smp.vm_cr=OldVmCr; stock_smp.vm_cr_changed=vm_cr_changed;
    logged_writes=0; harness_serial[0]=0; harness_entries=0; harness_exits=0; harness_script=0;
    return run_standalone_l2(reservation);
}

#if HV_FORCED_EXIT
/* A refused setup skips the join, which alone releases the processors that
 * hold for it: they are released all the same, and find no board. */
static int others_are_released(void)
{
    memset(others,0,sizeof others); apic_base_reads=0;
    const char *stop=launch(TRUE);
    CHECK(stop && !strcmp(stop,"HOST APIC DISABLED") && apic_base_reads==3 && !harness_entries);
    CHECK(others[2].join && !others[1].join && !stock_board.smp);
    CHECK(last(WriteMsr,MSR_VM_CR)<last(Stgi,0) && last(Stgi,0)<64);
    return 0;
}
#else
/* What the bring-up changed is put back before STGI, and SVM is switched off
 * after it. */
static int host_is_restored(void)
{
    const char *stop=launch(TRUE);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==1 && logged_writes<64);
    const unsigned vm_cr=last(WriteMsr,MSR_VM_CR), hsave=last(WriteMsr,MSR_HSAVE), efer=last(WriteMsr,MSR_EFER), stgi=last(Stgi,0);
    CHECK(vm_cr<64 && hsave<64 && efer<64 && stgi<64);
    CHECK(host_log[vm_cr].value==OldVmCr && host_log[hsave].value==OldHsave && host_log[efer].value==0x1d01);
    CHECK(last(Clgi,0)<vm_cr && vm_cr<stgi && hsave<stgi && stgi<efer && !stock_smp.vm_cr_changed);
    CHECK(stock_board.ports.vcpus==1 && !stock_board.smp);
    return 0;
}
/* A bring-up that changed nothing has nothing put back. */
static int nothing_to_restore(void)
{
    const char *stop=launch(FALSE);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && last(WriteMsr,MSR_VM_CR)==64);
    return 0;
}
#endif

int main(void)
{
    UINT8 *flash=reservation+(size_t)W01Flash*W01Page;
    CHECK(read_flash("build\\w01\\W01VARS.FD",flash,W01VarsBytes));
    CHECK(read_flash("build\\w01\\W01CODE.FD",flash+W01VarsBytes,W01CodeBytes));
    CHECK(harness_dram() && q35_low_ram_bind(&stock_ram,(UINTN)harness_dram(),Q35_LOW_DRAM_BYTES) && harness_ram(0,W01Page));
    harness_on_msr=at_msr; harness_host_gdt=1;
#if HV_FORCED_EXIT
    CHECK(!others_are_released());
    puts("stock run launch: PASS (the forced exit refused on the first processor: the others are released, no entry)");
#else
    CHECK(!host_is_restored());
    CHECK(!nothing_to_restore());
    puts("stock run launch: PASS (the first processor admitted, one entry, VM_CR and VM_HSAVE_PA put back before STGI and EFER after it)");
#endif
    return 0;
}
