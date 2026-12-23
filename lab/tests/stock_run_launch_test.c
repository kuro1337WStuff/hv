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
static int machine_nasid=8, machine_svm_edx=0x89, machine_leaf7_ebx, machine_leaf8_ebx=4;
static UINT64 machine_vm_cr;
static void machine_cpuid(int r[4], unsigned leaf)
{
    r[0]=r[1]=r[2]=r[3]=0;
    switch (leaf) {
    case 0: r[0]=0x10; r[1]=0x68747541; r[3]=0x69746e65; r[2]=0x444d4163; break; /* AuthenticAMD */
    case 1: r[2]=(int)((1u<<31)|(3u<<26)); r[3]=(int)0xffffffff; break;
    case 7: r[1]=machine_leaf7_ebx; r[2]=1<<22; break;
    case 0xd: r[0]=7; r[1]=832; break;
    case 0x40000000u: r[0]=0x40000010; r[1]=0x61774d56; r[2]=0x4d566572; r[3]=0x65726177; break; /* VMwareVMware */
    case 0x40000001u: r[0]=0x31237648; break;
    case 0x40000003u: r[0]=2; break;
    case 0x80000000u: r[0]=(int)0x8000000au; break;
    case 0x80000001u: r[2]=4; r[3]=(int)0xffffffff; break;
    case 0x80000008u: r[0]=48; r[1]=machine_leaf8_ebx; break;
    case 0x8000000au: r[0]=1; r[1]=machine_nasid; r[3]=machine_svm_edx; break;
    default: break;
    }
}
/* The machine's clock chip: a stopped date in BCD and 24 hours, 2026-12-31
 * 23:59:07, or no chip at all. */
static struct { UINT8 index; int absent; unsigned accesses; UINT64 at_clock; } rtc;
static UINT64 machine_time(void); /* the reference counter, without reading it */
static UINT8 machine_in(unsigned port)
{
    ++rtc.accesses; rtc.at_clock=machine_time();
    if (rtc.absent) return 0xff;
    if (port==0x70) return rtc.index;
    switch (rtc.index&0x7f) {
    case 0: return 0x07; case 2: return 0x59; case 4: return 0x23; case 6: return 5; case 7: return 0x31;
    case 8: return 0x12; case 9: return 0x26; case 0xa: return 0x26; case 0xb: return 2; case 0xd: return 0x80;
    default: return 0x5a;
    }
}
static void machine_out(unsigned port, UINT8 value) { ++rtc.accesses; if (port==0x70) rtc.index=value; }
#define __inbyte(port) machine_in((unsigned)(port))
#define __outbyte(port,value) machine_out((unsigned)(port),(UINT8)(value))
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
static UINT64 machine_time(void) { return harness_clock; }

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static _Alignas(4096) UINT8 reservation[(size_t)StandaloneGuestPages*W01Page];
enum { OldHsave=0x1234000, OldVmCr=8 };
static UINT64 at_msr(unsigned index)
{
    return index==0x1b ? 0xfee00900u : index==MSR_HSAVE ? OldHsave : index==MSR_VM_CR ? machine_vm_cr : 0;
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

/* What the bring-up changed is put back before STGI, and SVM is switched off
 * after it. */
static int host_is_restored(void)
{
    const char *stop=launch(TRUE);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==1 && logged_writes<64);
    const unsigned vm_cr=last(WriteMsr,MSR_VM_CR), hsave=last(WriteMsr,MSR_HSAVE), efer=last(WriteMsr,MSR_EFER), stgi=last(Stgi,0);
    CHECK(vm_cr<64 && hsave<64 && efer<64 && stgi<64);
    CHECK(host_log[vm_cr].value==OldVmCr && host_log[hsave].value==OldHsave && host_log[efer].value==0xd01);
    CHECK(last(Clgi,0)<vm_cr && vm_cr<stgi && hsave<stgi && stgi<efer && !stock_smp.vm_cr_changed);
    CHECK(stock_board.ports.vcpus==1 && !stock_board.smp);
    return 0;
}
/* Before the first entry EFER.SVME is set, then VM_HSAVE_PA names the arena's
 * save page: VMRUN is #UD without the first (APM vol. 2 physical p. 985). */
static int svm_is_enabled(void)
{
    (void)launch(FALSE);
    unsigned efer=64, hsave=64;
    for (unsigned i=0;i<logged_writes && i<64;++i) {
        if (host_log[i].kind!=WriteMsr) continue;
        if (host_log[i].index==MSR_EFER && efer==64) efer=i;
        if (host_log[i].index==MSR_HSAVE && hsave==64) hsave=i;
    }
    CHECK(harness_entries==1 && efer<hsave && hsave<64);
    CHECK((host_log[efer].value&(SVME|0x800))==(SVME|0x800));
    CHECK(host_log[hsave].value==(UINTN)w01_page((StockArena *)reservation,HostSave));
    return 0;
}
/* A processor on which VMRUN cannot work is refused by name, with no write to
 * its state and no entry. */
static int refused(const char *name)
{
    const char *stop=launch(FALSE);
    return stop && !strcmp(stop,name) && !harness_entries && !logged_writes;
}
static int host_refusals(void)
{
    const UINT64 cr4=harness_cr4;
    machine_vm_cr=1u<<4; CHECK(refused("HOST SVM MODE")); machine_vm_cr=0; /* SVMDIS */
    harness_cr4=cr4|(1u<<12); CHECK(refused("HOST SVM MODE"));             /* LA57 */
    harness_cr4=cr4|(1u<<23); CHECK(refused("HOST SVM MODE"));             /* CET */
    harness_cr4=cr4;
    machine_nasid=1; CHECK(refused("NPT NRIP ASID")); machine_nasid=8;     /* no ASID but the host's */
    machine_svm_edx=0x88; CHECK(refused("NPT NRIP ASID"));                 /* no nested paging */
    machine_svm_edx=0x81; CHECK(refused("NPT NRIP ASID")); machine_svm_edx=0x89;
    harness_host_gdt=0; CHECK(refused("HOST GDT")); harness_host_gdt=1;
    CHECK(!refused("HOST GDT") && harness_entries==1);
    return 0;
}
/* Memory that is not writeback by the PAT ends the launch before any entry and
 * before the host's state is touched. */
static int memory_type_refused(void)
{
    const UINT64 good=harness_pat;
    harness_pat=(good&~0xffull)|4; /* PA0 = WT */
    const char *stop=launch(FALSE);
    harness_pat=good;
    CHECK(stop && !strcmp(stop,"CONTROL MEMORY TYPE") && !harness_entries && !logged_writes);
    CHECK(strstr(harness_serial,"HV:MEMTYPE:REFUSED:CPU=0000000000000000:VMCB:PA=") &&
          strstr(harness_serial,":MTRR=0000000000000006:PAT=0000000000000004\r\n"));
    return 0;
}
/* A bring-up that changed nothing has nothing put back. */
static int nothing_to_restore(void)
{
    const char *stop=launch(FALSE);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && last(WriteMsr,MSR_VM_CR)==64);
    return 0;
}

/* The log says once which of the three TLB instructions the board asked to
 * intercept, and the VMCB of the first entry holds the same. */
static UINT32 vector5_at_entry;
static void vector5_seen(unsigned entry) { const UINT8 *vmcb=stock_vcpu0.vmcb; if (!entry) vector5_at_entry=FIELD(UINT32,0x14); }
static int vector5_is_printed(void)
{
    static const struct { int leaf7_ebx, leaf8_ebx, svm_edx; UINT32 vector; const char *line; } machine[3]={
        {0,4,0x89,0,"HV:CPU:VECTOR5=0000000000000000\r\n"},
        {1<<10,4,0x89,4,"HV:CPU:VECTOR5=0000000000000004\r\n"},
        {1<<10,4|8,0x89|1<<24,0x15,"HV:CPU:VECTOR5=0000000000000015\r\n"}};
    harness_on_entry=vector5_seen;
    for (unsigned i=0;i<3;++i) {
        machine_leaf7_ebx=machine[i].leaf7_ebx; machine_leaf8_ebx=machine[i].leaf8_ebx; machine_svm_edx=machine[i].svm_edx;
        const char *stop=launch(FALSE);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==1 && vector5_at_entry==machine[i].vector);
        const char *line=strstr(harness_serial,machine[i].line);
        CHECK(line && !strstr(line+1,"HV:CPU:VECTOR5="));
    }
    harness_on_entry=0; machine_leaf7_ebx=0; machine_leaf8_ebx=4; machine_svm_edx=0x89;
    return 0;
}

static UINT8 date_at_entry[8];
static void date_seen(unsigned entry)
{
    static const UINT8 at[8]={0,2,4,6,7,8,9,0x32};
    if (!entry) for (unsigned i=0;i<8;++i) date_at_entry[i]=stock_ram.cmos[at[i]];
}
/* The guest's clock has the machine's date before the first entry, taken when
 * no board time has passed; without a chip it has the fallback, and one line
 * says why. The run goes on in both cases. */
static int date_is_taken(void)
{
    static const UINT8 of_machine[8]={0x07,0x59,0x23,5,0x31,0x12,0x26,0x20}, fallback[8]={0,0,0,7,1,1,0,0x20};
    harness_on_entry=date_seen;
    rtc.accesses=0; rtc.absent=0;
    const char *stop=launch(FALSE);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==1 && !memcmp(date_at_entry,of_machine,8));
    CHECK(rtc.accesses && stock_board.clock.epoch==rtc.at_clock+7); /* the next reading of the counter is the epoch */
    CHECK(strstr(harness_serial,"HV:RTC:DATE=0020261231235907\r\n") && !strstr(harness_serial,"HV:RTC:NODATE"));
    rtc.accesses=0; rtc.absent=1;
    stop=launch(FALSE);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==1 && !memcmp(date_at_entry,fallback,8) && rtc.accesses<200000);
    CHECK(strstr(harness_serial,"HV:RTC:NODATE:WHY=UPDATE:A=00000000000000FF:B=00000000000000FF:D=00000000000000FF:RAW=0000000000000000\r\n") &&
          !strstr(harness_serial,"HV:RTC:DATE="));
    harness_on_entry=0; rtc.absent=0;
    return 0;
}

int main(void)
{
    UINT8 *flash=reservation+(size_t)W01Flash*W01Page;
    CHECK(read_flash("build\\w01\\W01VARS.FD",flash,W01VarsBytes));
    CHECK(read_flash("build\\w01\\W01CODE.FD",flash+W01VarsBytes,W01CodeBytes));
    CHECK(harness_dram() && q35_low_ram_bind(&stock_ram,(UINTN)harness_dram(),Q35_LOW_DRAM_BYTES) && harness_ram(0,W01Page));
    harness_on_msr=at_msr; harness_host_gdt=1;
    harness_efer=0xd01; /* without SVME: the launch has to set it */
    CHECK(!host_is_restored());
    CHECK(!nothing_to_restore());
    CHECK(!memory_type_refused());
    CHECK(!svm_is_enabled());
    CHECK(!host_refusals());
    CHECK(!date_is_taken());
    CHECK(!vector5_is_printed());
    puts("stock run launch: PASS (the first processor admitted, one entry, VM_CR and VM_HSAVE_PA put back before STGI and EFER after it; the machine's date taken before board time zero, or the fallback and its line)");
    return 0;
}
