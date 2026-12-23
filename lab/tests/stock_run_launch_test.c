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
 * With /DHV_FORCED_EXIT=1 the cases that look at the restore of the host are
 * replaced by two others. The first processor's setup of
 * the forced exit is refused, and the processors that hold for the join are
 * released. And it is accepted: the local APIC is the harness's, in x2APIC
 * mode, where its registers are MSRs, so that the board's own access functions
 * reach it. The gates of stock_forced_exit.asm do not run here
 * (stock_forced_exit_gate_test.c has them): the test follows their two pointers.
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
#include <string.h>

/* ---- the machine ---- */
enum { Stgi=1, Clgi, WriteMsr };
enum { OldHsave=0x1234000, OldVmCr=8 };
static struct { int kind; unsigned index; UINT64 value; } host_log[64];
static unsigned logged_writes;
static void note(int kind, unsigned index, UINT64 value)
{
    if (logged_writes<64) { host_log[logged_writes].kind=kind; host_log[logged_writes].index=index; host_log[logged_writes].value=value; }
    ++logged_writes;
}
static int machine_nasid=8, machine_svm_edx=0x89, machine_leaf7_ebx, machine_leaf8_ebx=4, machine_ext21=-1;
static UINT64 machine_vm_cr, vm_cr_at_launch=OldVmCr;
static UINT8 machine_idt[4096], machine_pic[2]; /* pic: the masks of the two 8259s */
/* The host when GIF is set again: what was held is taken from then on, an INIT
 * as VM_CR.R_INIT says, an interrupt through this IDT. */
static struct { UINT64 vm_cr; UINT8 idt[4096], pic[2]; } machine_at_stgi;
static void machine_stgi(void)
{
    note(Stgi,0,0);
    machine_at_stgi.vm_cr=machine_vm_cr;
    memcpy(machine_at_stgi.idt,machine_idt,sizeof machine_idt);
    memcpy(machine_at_stgi.pic,machine_pic,sizeof machine_pic);
}
static void machine_sidt(void *idtr)
{
    const UINT16 limit=sizeof machine_idt-1;
    const UINT64 base=(UINTN)machine_idt;
    memcpy(idtr,&limit,2); memcpy((UINT8 *)idtr+2,&base,8);
}
static void machine_wrmsr(unsigned index, UINT64 value); /* behind the harness, which has the local APIC */
static void machine_cpuid(int r[4], unsigned leaf, unsigned sub)
{
    /* Its caches: L1 data, L1 code, L2 and one of its two L3 of 32 MB. */
    static const UINT32 caches[4][4]={{0x00004121,0x02c0003f,0x3f,0},{0x00004122,0x01c0003f,0x3f,0},
                                      {0x00004143,0x03c0003f,0x3ff,2},{0x0003c163,0x03c0003f,0x7fff,1}};
    r[0]=r[1]=r[2]=r[3]=0;
    switch (leaf) {
    case 0: r[0]=0x10; r[1]=0x68747541; r[3]=0x69746e65; r[2]=0x444d4163; break; /* AuthenticAMD */
    case 1: r[0]=0x00a40f41; r[2]=(int)((1u<<31)|(3u<<26)|0x42400002u); r[3]=(int)0xffffffff; break;
    case 7: if (!sub) { r[0]=1; r[1]=machine_leaf7_ebx|~(1<<10); r[2]=(1<<22)|(1<<8); r[3]=-1; } break; /* INVPCID on demand */
    case 0xb: r[0]=1; r[1]=2; r[2]=0x100; break;
    case 0xd: r[0]=7; r[1]=832; break;
    case 0x40000000u: r[0]=0x40000010; r[1]=0x61774d56; r[2]=0x4d566572; r[3]=0x65726177; break; /* VMwareVMware */
    case 0x40000001u: r[0]=0x31237648; break;
    case 0x40000003u: r[0]=2; break;
    case 0x80000000u: r[0]=(int)0x80000026u; break;
    case 0x80000001u: r[2]=(1<<22)|0x1e4; r[3]=(int)0xffffffff; break;
    case 0x80000008u: r[0]=48; r[1]=machine_leaf8_ebx; break;
    case 0x8000000au: r[0]=1; r[1]=machine_nasid; r[3]=machine_svm_edx; break;
    case 0x80000002u: case 0x80000003u: case 0x80000004u: case 0x80000005u: case 0x80000006u:
        for (unsigned i=0;i<4;++i) r[i]=(int)(0x4e410000u|(leaf&0xff)<<4|i); /* the name and the caches */
        if (leaf==0x80000006u) r[3]=0x02009140; /* 64 MB of L3 in the package */
        break;
    case 0x8000001au: r[0]=r[1]=r[2]=r[3]=-1; break;
    case 0x8000001du: for (unsigned i=0;i<4 && sub<4;++i) r[i]=(int)caches[sub][i]; break;
    case 0x80000021u: r[0]=machine_ext21; break;
    case 0x80000026u: if (sub<2) r[2]=(int)((sub+1)<<8|sub); break;
    default: break;
    }
}
/* The machine's clock chip: a stopped date in BCD and 24 hours, 2026-12-31
 * 23:59:07, or no chip at all. */
static struct { UINT8 index; int absent; unsigned accesses; UINT64 at_clock; } rtc;
static UINT64 machine_time(void); /* the reference counter, without reading it */
static UINT8 machine_in(unsigned port)
{
    if (port==0x21 || port==0xa1) return machine_pic[port==0xa1];
    ++rtc.accesses; rtc.at_clock=machine_time();
    if (rtc.absent) return 0xff;
    if (port==0x70) return rtc.index;
    switch (rtc.index&0x7f) {
    case 0: return 0x07; case 2: return 0x59; case 4: return 0x23; case 6: return 5; case 7: return 0x31;
    case 8: return 0x12; case 9: return 0x26; case 0xa: return 0x26; case 0xb: return 2; case 0xd: return 0x80;
    default: return 0x5a;
    }
}
static void machine_out(unsigned port, UINT8 value)
{
    if (port==0x21 || port==0xa1) { machine_pic[port==0xa1]=value; return; }
    ++rtc.accesses; if (port==0x70) rtc.index=value;
}
#define __inbyte(port) machine_in((unsigned)(port))
#define __outbyte(port,value) machine_out((unsigned)(port),(UINT8)(value))
#define __cpuid(r,leaf) machine_cpuid((r),(unsigned)(leaf),0)
#define __cpuidex(r,leaf,subleaf) machine_cpuid((r),(unsigned)(leaf),(unsigned)(subleaf))
#define __writemsr(index,value) machine_wrmsr((unsigned)(index),(UINT64)(value))
#define __svm_clgi() note(Clgi,0,0)
#define __svm_stgi() machine_stgi()
#define __sidt(idtr) machine_sidt(idtr)
#define __readeflags() ((UINT64)2)
#define __readcr2() ((UINT64)0)
#define __readcr3() ((UINT64)0x1000)
#define __writecr2(value) ((void)(value))
#define __writecr4(value) ((void)(value))
/* The host's debug registers; the write to DR7 has to be the last one. */
static UINT64 host_dr[8];
static unsigned dr_order;
static void write_dr(unsigned index, UINT64 value) { host_dr[index]=value; dr_order=index; }
#define __readdr(index) (host_dr[index])
#define __writedr(index,value) write_dr((index),(UINT64)(value))
#define _xsetbv(index,value) ((void)(value))
#include "stock_vcpu_harness.h"
static UINT64 machine_time(void) { return harness_clock; }

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static _Alignas(4096) UINT8 reservation[(size_t)StandaloneGuestPages*W01Page];
static UINT64 apic_base=0xfee00900u;
#if HV_FORCED_EXIT
static unsigned apic_base_reads;
static StockSmpCpu others[3];
/* The APIC base is read by the admission (w01_host_ready), by the bring-up and
 * then by the setup of the forced exit. Before that third reading a bring-up
 * that is not refused has left its processors: `brought_up` does it. */
static void (*brought_up)(void);
/* Slot 1 was not admitted and slot 2 holds for the join. The local APIC reads
 * as switched off, so the setup is refused before it touches anything. */
static void one_holds(void)
{
    others[1].state=others[2].state=StockSmpDone;
    others[1].verdict=StockSmpSvmDisabled; others[2].verdict=StockSmpAdmitted; others[2].pass=TRUE;
    stock_smp.cpu=others; stock_smp.cpus=3;
    apic_base=0xfee00100u;
}
/* Slot 1 was not admitted, so the board has one vCPU all the same, and the
 * bring-up has redirected INITs. */
static void nobody_holds(void)
{
    others[1].state=StockSmpDone; others[1].verdict=StockSmpSvmDisabled;
    stock_smp.cpu=others; stock_smp.cpus=2; stock_smp.refusal=NULL;
    machine_vm_cr=OldVmCr|2;
}
#endif
static UINT64 at_msr(unsigned index)
{
#if HV_FORCED_EXIT
    if (index>=0x800 && index<0x900) return harness_apic_read(NULL,(index-0x800)<<4);
    if (index==0x1b && ++apic_base_reads==3 && brought_up) brought_up();
#endif
    return index==0x1b ? apic_base : index==MSR_HSAVE ? OldHsave : index==MSR_VM_CR ? machine_vm_cr : 0;
}
static void machine_wrmsr(unsigned index, UINT64 value)
{
#if HV_FORCED_EXIT
    if (index>=0x800 && index<0x900) { harness_apic_write(NULL,(index-0x800)<<4,(UINT32)value); return; }
#endif
    if (index==MSR_VM_CR) machine_vm_cr=value;
    note(WriteMsr,index,value);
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

/* One launch with `count` scripted exits, then INVALID VMCB. VM_CR was changed
 * by the bring-up or not. */
static const char *launch(BOOLEAN vm_cr_changed, const HarnessExit *script, unsigned count)
{
    machine_vm_cr=vm_cr_at_launch; memset(&machine_at_stgi,0,sizeof machine_at_stgi);
    memset(&stock_bsp,0,sizeof stock_bsp); /* the image launches once, with a cold record */
    memset(&stock_smp,0,sizeof stock_smp);
    stock_smp.refusal="REFUSED BY THE TEST"; stock_smp.vm_cr=OldVmCr; stock_smp.vm_cr_changed=vm_cr_changed;
    for (unsigned i=0;i<8;++i) host_dr[i]=0x1000+i;
    logged_writes=0; harness_serial[0]=0; harness_entries=0; harness_exits=count; harness_script=script;
    return run_standalone_l2(reservation);
}

#if HV_FORCED_EXIT
/* A refused setup skips the join, which alone releases the processors that
 * hold for it: they are released all the same, and find no board. */
static int others_are_released(void)
{
    memset(others,0,sizeof others); apic_base_reads=0; brought_up=one_holds;
    const char *stop=launch(TRUE,NULL,0);
    CHECK(stop && !strcmp(stop,"HOST APIC DISABLED") && apic_base_reads==3 && !harness_entries);
    CHECK(others[2].join && !others[1].join && !stock_board.smp);
    CHECK(last(WriteMsr,MSR_VM_CR)<last(Stgi,0) && last(Stgi,0)<64);
    return 0;
}

static unsigned reports, halts, nmi_went_wrong;
static void image_reports(void) { ++reports; } /* what StockDlNmiNext and StockDlFaultNext are in the image: StockDlNmiReport */
static void image_halts(void) { ++halts; }     /* and L1Halt */
/* In the first guest: the gates send an NMI that is not the timer window's, and
 * a processor that took a fault, to where the two pointers lead. Then the
 * board's timer is due. */
static void at_first_entry(unsigned n)
{
    if (n) return;
    ((void (*)(void))(UINTN)StockDlNmiNext)();
    nmi_went_wrong=halts+harness_fault_marks;
    ((void (*)(void))(UINTN)StockDlFaultNext)();
    harness_apic.pending=1;
}
/* A launch whose timer is set up, with the bring-up refused and with it on. The
 * timer ends a guest's run. An NMI of another window reaches the gate that
 * knows the kicks, and a fault leaves its mark, if there are other processors;
 * without them both stay the image's. The host is as before when GIF is set:
 * the setup found R_INIT set by the bring-up and puts that back, so what the
 * bring-up changed has to be undone after it. */
static int launched_with_a_timer(void)
{
    static const HarnessExit timer_exit[1]={{0x60,0,0,0,0}};
    static UINT8 idt[sizeof machine_idt];
    for (size_t i=0;i<sizeof idt;++i) idt[i]=(UINT8)(i*7+3);
    for (unsigned on=0;on<2;++on) {
        memcpy(machine_idt,idt,sizeof idt); machine_pic[0]=0xb8; machine_pic[1]=0x8e;
        harness_apic_cold();
        memset(others,0,sizeof others); apic_base_reads=0; apic_base=0xfee00d00u; brought_up=on ? nobody_holds : NULL;
        StockDlNmiNext=(UINTN)image_reports; StockDlFaultNext=(UINTN)image_halts;
        reports=halts=harness_nmi_gates=harness_fault_marks=0; nmi_went_wrong=1;
        harness_on_entry=at_first_entry;
        const char *stop=launch((BOOLEAN)(on!=0),timer_exit,1);
        harness_on_entry=0;
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2 && apic_base_reads==3 && !stock_board.smp);
        CHECK(harness_apic.eois==2); /* the self-test's interrupt and the exit's */
        CHECK((strstr(harness_serial,"HV:FEXIT:ON:X2=0000000000000001:")!=0)==HV_DBG_BOOT);
        CHECK((strstr(harness_serial,"HV:FEXIT:TOTAL:EXITS=0000000000000001:")!=0)==HV_DBG_COUNTERS);
        CHECK(harness_nmi_gates==on && reports==1u-on && !nmi_went_wrong);
        CHECK(harness_fault_marks==on && halts==1u-on);
        CHECK(machine_at_stgi.vm_cr==OldVmCr);
        CHECK(!memcmp(machine_at_stgi.idt,idt,sizeof idt) && machine_at_stgi.pic[0]==0xb8 && machine_at_stgi.pic[1]==0x8e);
    }
    return 0;
}
/* The other cases: a timer that is accepted, and no other processor. */
static void timer_accepted(void)
{
    harness_apic_cold();
    memset(others,0,sizeof others); apic_base_reads=0; apic_base=0xfee00d00u; brought_up=NULL;
}
#else
static void timer_accepted(void) { }
/* What the bring-up changed is put back before STGI, and SVM is switched off
 * after it. */
static int host_is_restored(void)
{
    const char *stop=launch(TRUE,NULL,0);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==1 && logged_writes<64);
    const unsigned vm_cr=last(WriteMsr,MSR_VM_CR), hsave=last(WriteMsr,MSR_HSAVE), efer=last(WriteMsr,MSR_EFER), stgi=last(Stgi,0);
    CHECK(vm_cr<64 && hsave<64 && efer<64 && stgi<64);
    CHECK(host_log[vm_cr].value==OldVmCr && host_log[hsave].value==OldHsave && host_log[efer].value==0xd01);
    CHECK(last(Clgi,0)<vm_cr && vm_cr<stgi && hsave<stgi && stgi<efer && !stock_smp.vm_cr_changed);
    CHECK(stock_board.ports.vcpus==1 && !stock_board.smp);
    for (unsigned i=0;i<8;++i) CHECK(host_dr[i]==0x1000+i);
    CHECK(dr_order==7);
    return 0;
}
/* A bring-up that changed nothing has nothing put back. */
static int nothing_to_restore(void)
{
    const char *stop=launch(FALSE,NULL,0);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && last(WriteMsr,MSR_VM_CR)==64);
    return 0;
}
#endif
/* Before the first entry EFER.SVME is set, then VM_HSAVE_PA names the arena's
 * save page: VMRUN is #UD without the first (APM vol. 2 physical p. 985). */
static int svm_is_enabled(void)
{
    timer_accepted();
    (void)launch(FALSE,NULL,0);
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
    timer_accepted();
    const char *stop=launch(FALSE,NULL,0);
    return stop && !strcmp(stop,name) && !harness_entries && !logged_writes;
}
static int host_refusals(void)
{
    const UINT64 cr4=harness_cr4;
    vm_cr_at_launch=OldVmCr|1u<<4; CHECK(refused("HOST SVM MODE")); vm_cr_at_launch=OldVmCr; /* SVMDIS */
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
    timer_accepted();
    const char *stop=launch(FALSE,NULL,0);
    harness_pat=good;
    CHECK(stop && !strcmp(stop,"CONTROL MEMORY TYPE") && !harness_entries && !logged_writes);
    CHECK(strstr(harness_serial,"HV:MEMTYPE:REFUSED:CPU=0000000000000000:VMCB:PA=") &&
          strstr(harness_serial,":MTRR=0000000000000006:PAT=0000000000000004\r\n"));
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
        const char *stop=launch(FALSE,NULL,0);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==1 && vector5_at_entry==machine[i].vector);
        const char *line=strstr(harness_serial,machine[i].line);
        CHECK((line!=0)==HV_DBG_CPU && (!line || !strstr(line+1,"HV:CPU:VECTOR5=")));
    }
    harness_on_entry=0; machine_leaf7_ebx=0; machine_leaf8_ebx=4; machine_svm_edx=0x89;
    return 0;
}

/* The machine's name, caches, topology leaves and flags reach the guest: taken
 * at the launch and answered by its CPUID exits, with the size of one L3 where
 * the machine gives the sum of two. The hypervisor this machine names at
 * 4000_0000h does not. One line says what the machine is and what is shown. */
static UINT32 asked_leaf, asked_sub;
static void ask_leaf(UINT8 *vmcb, UINT64 *frame) { *stock_cpu_gpr(vmcb,frame,0)=asked_leaf; *stock_cpu_gpr(vmcb,frame,1)=asked_sub; }
/* RDX at the first entry: the machine's signature, as after a reset. */
static UINT64 rdx_at_entry;
static void rdx_seen(unsigned entry) { if (!entry) rdx_at_entry=stock_vcpu0.frame[2]; }
static int identity_is_taken(void)
{
    static const HarnessExit ask[1]={{0x72,0,0,2,ask_leaf}};
    static const struct { UINT32 leaf, sub, w[4]; } t[]={
        {0x80000003u,0,{0x4e410030,0x4e410031,0x4e410032,0x4e410033}},
        {0x80000006u,0,{0x4e410060,0x4e410061,0x4e410062,0x01009140}},
        {0x40000000u,0,{0,0,0,0}},
        {0x00000007u,0,{1,0x218c0308,0x100,0x10}},
        {0x0000000bu,1,{0,1,0x201,0}},
        {0x8000001au,0,{0xf,0,0,0}},
        {0x8000001du,3,{0x163,0x03c0003f,0x7fff,1}},
        {0x80000021u,0,{0x6019ce66,0,0,0}},
        {0x80000026u,1,{0,1,0x201,0}}};
    for (unsigned i=0;i<sizeof(t)/sizeof(t[0]);++i) {
        asked_leaf=t[i].leaf; asked_sub=t[i].sub;
        memset(&stock_cpuid_image,0x5a,sizeof stock_cpuid_image);
        rdx_at_entry=~UINT64_C(0); harness_on_entry=rdx_seen;
        const char *stop=launch(FALSE,ask,1);
        harness_on_entry=0;
        CHECK(rdx_at_entry==0x00a40f41u);
        UINT8 *vmcb=w01_page((StockArena *)reservation,Vmcb);
        UINT64 *frame=stock_vcpu0.frame;
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
        CHECK(FIELD(UINT64,Rax)==t[i].w[0] && frame[0]==t[i].w[1] && frame[1]==t[i].w[2] && frame[2]==t[i].w[3]);
    }
    CHECK((strstr(harness_serial,"HV:CPUID:HOST:SIG=0000000000A40F41:STD=0000000000000010:EXT=0000000080000026:C1=00000000CE400002:"
                                 "D1=00000000FFFFFFFF:C81=00000000004001E4:D81=00000000FFFFFFFF:B7=00000000FFFFFBFF:C7=0000000000400100:"
                                 "D7=00000000FFFFFFFF:A821=00000000FFFFFFFF:GUEST:SIG=0000000000A40F41:"
                                 "STD=0000000000000010:EXT=0000000080000026:C1=0000000042982203:D1=000000000789FBFD:"
                                 "C81=00000000004001E1:D81=0000000021D1FBFD:B7=00000000218C0308:C7=0000000000000100:"
                                 "D7=0000000000000010:A821=000000006019CE66\r\n")!=0)==HV_DBG_BOOT);
    return 0;
}
/* The six name MSRs hold the text of CPUID 8000_0002h-8000_0004h, EBX:EAX and
 * EDX:ECX of each leaf in turn; their neighbours stay zero. */
static UINT32 asked_msr;
static void ask_msr(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; frame[1]=asked_msr; }
static int name_msrs_are_the_leaves(void)
{
    static const HarnessExit read[1]={{0x7c,0,0,2,ask_msr}};
    static const struct { UINT32 msr, low, high; } t[]={
        {0xc001002fu,0,0},
        {0xc0010030u,0x4e410020,0x4e410021},{0xc0010031u,0x4e410022,0x4e410023},
        {0xc0010032u,0x4e410030,0x4e410031},{0xc0010033u,0x4e410032,0x4e410033},
        {0xc0010034u,0x4e410040,0x4e410041},{0xc0010035u,0x4e410042,0x4e410043},
        {0xc0010036u,0,0}};
    for (unsigned i=0;i<sizeof(t)/sizeof(t[0]);++i) {
        asked_msr=t[i].msr;
        memset(&stock_cpuid_image,0x5a,sizeof stock_cpuid_image);
        const char *stop=launch(FALSE,read,1);
        UINT8 *vmcb=w01_page((StockArena *)reservation,Vmcb);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
        CHECK((UINT32)FIELD(UINT64,Rax)==t[i].low && (UINT32)stock_vcpu0.frame[2]==t[i].high);
    }
    return 0;
}
/* C001_1029h starts with SerializeLfence, bit 1, exactly when the machine says
 * that its LFENCE is always serializing, 8000_0021h EAX[2]. */
static int lfence_msr_is_the_flag(void)
{
    static const HarnessExit read[1]={{0x7c,0,0,2,ask_msr}};
    static const struct { int flags; UINT32 low; } t[]={{-1,2},{4,2},{~4,0},{0,0}};
    asked_msr=0xc0011029u;
    for (unsigned i=0;i<sizeof(t)/sizeof(t[0]);++i) {
        machine_ext21=t[i].flags;
        const char *stop=launch(FALSE,read,1);
        machine_ext21=-1;
        UINT8 *vmcb=w01_page((StockArena *)reservation,Vmcb);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
        CHECK((UINT32)FIELD(UINT64,Rax)==t[i].low && !(UINT32)stock_vcpu0.frame[2]);
    }
    return 0;
}
/* Each half of that line has its own largest functions. No admitted machine
 * shows it, because there both are the same: here is one that ends earlier. */
static int line_has_two_halves(void)
{
#if HV_DBG_BOOT
    static StockCpuidMachine small;
    small.max_std=1; small.max_ext=0x80000001u; small.signature=0x00a40f41u;
    stock_cpuid_take(&small,&stock_cpuid_image);
    harness_serial[0]=0;
    stock_cpuid_boot_line(&small);
    CHECK(strstr(harness_serial,"HV:CPUID:HOST:SIG=0000000000A40F41:STD=0000000000000001:EXT=0000000080000001:"));
    CHECK(strstr(harness_serial,":GUEST:SIG=0000000000A40F41:STD=0000000000000006:EXT=0000000080000008:"));
#endif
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
    rtc.accesses=0; rtc.absent=0; timer_accepted();
    const char *stop=launch(FALSE,NULL,0);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==1 && !memcmp(date_at_entry,of_machine,8));
    CHECK(rtc.accesses && stock_board.clock.epoch==rtc.at_clock+7); /* the next reading of the counter is the epoch */
    CHECK((strstr(harness_serial,"HV:RTC:DATE=0020261231235907\r\n")!=0)==HV_DBG_BOOT && !strstr(harness_serial,"HV:RTC:NODATE"));
    rtc.accesses=0; rtc.absent=1; timer_accepted();
    stop=launch(FALSE,NULL,0);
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
#if HV_FORCED_EXIT
    CHECK(!others_are_released());
    CHECK(!launched_with_a_timer());
#else
    CHECK(!host_is_restored());
    CHECK(!nothing_to_restore());
#endif
    CHECK(!memory_type_refused());
    CHECK(!svm_is_enabled());
    CHECK(!host_refusals());
    CHECK(!date_is_taken());
    CHECK(!vector5_is_printed());
    CHECK(!identity_is_taken());
    CHECK(!name_msrs_are_the_leaves());
    CHECK(!lfence_msr_is_the_flag());
    CHECK(!line_has_two_halves());
#if HV_FORCED_EXIT
    puts("stock run launch: PASS (the forced exit refused on the first processor: the others are released, no entry; accepted: the timer ends a run, NMIs and faults go where the bring-up says, the host is as before at STGI; refusals and the machine's date as without it)");
#else
    puts("stock run launch: PASS (the first processor admitted, one entry, VM_CR and VM_HSAVE_PA put back before STGI and EFER after it; the machine's date taken before board time zero, or the fallback and its line)");
#endif
    return 0;
}
