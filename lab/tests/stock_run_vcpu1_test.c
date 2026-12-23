/* Host check that an exit of vCPU 1 on a board of two is handled with the state
 * of vCPU 1 (firmware/stock_uefi.h with HV_STOCK_SMP = 2). The run loop hands
 * each owner the VMCB, register frame, event state, MSR bank and local APIC of
 * the vCPU that exits. Handed those of vCPU 0, a #DB or #GP of vCPU 1 would be
 * injected into vCPU 0.
 *
 * The firmware's own loop runs vCPU 1 through scripted exits. Two things are
 * checked after each run: what the entries of vCPU 1 ran with, and that vCPU 0,
 * its VMCB, register frame and router record are what they were, byte for byte,
 * but for the request words the final stop posts to. vCPU 0 holds other register
 * and local APIC values than vCPU 1, so reading them shows as well.
 *
 *   exit of vCPU 1                              required
 *   HLT with RFLAGS.TF                          the named stop; nothing retired
 *   HLT                                         retired; the vector that wakes it is vCPU 1's
 *   CPUID, IN, local APIC store and the two     complete once; one #DB, DR6.BS set, shadow
 *     firmware stores, with TF, RF and a shadow and RF clear
 *   WRMSR of a non-canonical FS.base, bad PAT   one #GP(0) at the same RIP, the old value
 *   the FS.base repaired, restarted with RF     stored, RF clear
 *   #GP within the delivery of an interrupt     #GP injected, the vector back in IRR
 *   MOV DR6 and DR7 outside 64-bit code         bits 31:0
 *   WRMSR and RDMSR of TSC_AUX, MOV CR8,        this vCPU's bank and local APIC
 *     load of the APIC ID
 *
 * The stepped and the refused instruction also run with the next entry given up
 * for a kick, whose NMI exit then cuts the delivery of the event: the event must
 * reach the guest all the same.
 *
 * The pinned PE store is admitted under the VMware vendor leaf for one image
 * text only: both are stand-ins, as in stock_step_trap_test.c. Without TF
 * stock_lazy_write_page() takes that fault first. No processor is started and
 * no guest instruction runs.
 *
 * Needs the staged build inputs (see the harness). From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_run_vcpu1_test.c
 * Also with /DHV_BUILD_DEBUG=0.
 */
#define HV_STOCK_SMP 2
static void seam_unlock(void);
#define STOCK_BOARD_UNLOCKED(board) ((void)(board), seam_unlock())
#include <Uefi.h> /* before the compiler's headers, as in the harness */
#include <intrin.h>
#include <string.h>
#include "../../firmware/hv_sha256.h"
static const UINT8 *image_pin; /* digest the text of the pinned PE image is given */
static void image_digest(const UINT8 *data, size_t bytes, UINT8 out[32])
{
    if (image_pin && bytes==0x1740) memcpy(out,image_pin,32); else hv_sha256(data,bytes,out);
}
#define hv_sha256(data,bytes,out) image_digest(data,bytes,out)
static void vendor_cpuid(int r[4], int leaf)
{
    __cpuid(r,leaf);
    if (leaf==0x40000000) { r[1]=0x61774d56; r[2]=0x4d566572; r[3]=0x65726177; }
}
#define __cpuid(r,leaf) vendor_cpuid(r,leaf)
#include "stock_vcpu_harness.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s [case %u, kicked %d]\n",__LINE__,#e,row,kicked); return 1; } } while (0)
static unsigned row;
static int kicked;

#define DB UINT64_C(0x80000301)  /* EVENTINJ: valid, exception, vector 1 */
#define GP UINT64_C(0x80000b0d)  /* valid, exception, error code 0, vector 13 */
#define RIP1 UINT64_C(0xfffff80000101000)
#define FINAL (UINT64_C(1)<<32)
#define FS_KEPT UINT64_C(0x123456789000)
#define FS_REFUSED UINT64_C(0x800000000000) /* bit 47 set, bits 63:48 clear: not canonical */
#define FS_REPAIRED UINT64_C(0x56789000)
#define PAT_COLD UINT64_C(0x0007040600070406)
enum { Vector=0x51, Entries=8 };
enum { RegA, RegC, RegD, RegB }; /* numbers of RAX, RCX, RDX and RBX */

static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page];
static StockArena *const arena=(StockArena *)arena_bytes;
static _Alignas(4096) UINT8 page0[EFI_PAGE_SIZE], page1[EFI_PAGE_SIZE];
static _Alignas(4096) StockXstatePair banks1;
static UINT64 frame1[14];
static StockBoard board;
static StockBoardSmp smp;
static StockCpu cpu[2];
static StockVcpu vcpu[2];
static StockSmpCpu records[2];
static UINT8 long_state[EFI_PAGE_SIZE]; /* save area of the 64-bit guest vCPU 1 is given */
static UINT64 start_rip;

static int bindable(void *ctx, uint32_t slot) { (void)ctx; (void)slot; return 1; }
static uint64_t clock_of(void *ctx) { (void)ctx; return stock_clock_read(); }
static int message_ready(void *ctx) { (void)ctx; return 1; }
static void message_send(void *ctx) { if (ctx==&smp.ipi[1]) harness_nmi_pending=1; }
static const StockKickOps test_ops={message_ready,message_send};
static void kick_vcpu1(void) { (void)stock_kick(&vcpu[1].words,&cpu[1].kick,STOCK_REQ_EVENT,&test_ops,&smp.ipi[1]); }

/* The kick lands after the lock is given up and before the VMRUN of this entry. */
static int kick_before;
static unsigned kicks;
static void seam_unlock(void)
{
    if (kick_before<0 || harness_entries!=(unsigned)kick_before || vcpu[1].words.state!=StockVcpuInGuest) return;
    kick_before=-1; ++kicks;
    kick_vcpu1();
}

/* A sleep the case does not expect: nobody would wake the processor. */
static void never_woken(void)
{
    fprintf(stderr,"case %u, kicked %d: vCPU 1 sleeps and nobody wakes it\n",row,kicked);
    exit(1);
}

/* What the entries of vCPU 1 ran with. */
static struct { UINT64 event, rip, flags, dr6, dr7, fs, pat, rax; UINT32 shadow, exceptions, control; } at[Entries];
static void look(unsigned n)
{
    UINT8 *vmcb=page1;
    if (!n) { /* the start state has been applied: go on as a 64-bit guest */
        memcpy(vmcb+Es,long_state+Es,EFI_PAGE_SIZE-Es);
        FIELD(UINT64,Rip)=start_rip;
    }
    if (n>=Entries) return;
    at[n].event=FIELD(UINT64,0xa8); at[n].rip=FIELD(UINT64,Rip); at[n].flags=FIELD(UINT64,Flags);
    at[n].dr6=FIELD(UINT64,Dr6); at[n].dr7=FIELD(UINT64,Dr7);
    at[n].fs=FIELD(UINT64,0x448); at[n].pat=FIELD(UINT64,Pat); at[n].rax=FIELD(UINT64,Rax);
    at[n].shadow=FIELD(UINT32,0x68)&1; at[n].exceptions=FIELD(UINT32,Exceptions); at[n].control=FIELD(UINT32,IntControl);
}

/* A cold board of two vCPUs; vCPU 1 has an accepted STARTUP. */
static int setup(void)
{
    UINT8 *vmcb=page0;
    start_rip=RIP1; image_pin=0;
    kick_before=-1; kicks=0; harness_nmi_pending=0; harness_serial[0]=0; harness_on_sleep=never_woken; harness_on_entry=0;
    if (harness_arena_cold(page0,arena)) return 0;
    memset(&smp,0,sizeof smp); memset(cpu,0,sizeof cpu); memset(frame1,0,sizeof frame1);
    stock_smp.cpu=records; stock_smp.cpus=2; StockNmiBoardStop=0;
    if (stock_board_join_number(&smp,2,bindable,0)) return 0;
    stock_cpu_bind_first(&cpu[0],arena,HarnessXstateBytes,harness_xcr0);
    stock_cpu_bind_first(&cpu[1],arena,HarnessXstateBytes,harness_xcr0);
    stock_vcpu_cold_first(&vcpu[0],arena);
    vcpu[0].vmcb=page0;
    stock_board_join_vcpu(&smp,0,&vcpu[0],&cpu[0],10,0,clock_of);
    stock_board_join_vmcb(page1,page0);
    stock_vcpu_cold_waiting(&vcpu[1],page1,frame1,&banks1,1);
    stock_board_join_vcpu(&smp,1,&vcpu[1],&cpu[1],20,0,clock_of);
    if (stock_board_cold(&board,arena,HARNESS_FEATURES,HarnessVector5,smp.count,smp.record,&cpu[0].clock)) return 0;
    stock_board_share(&board,&smp); smp.ops=test_ops;
    /* The guest's tables: DRAM from 1 GiB, the local APIC and the CODE flash,
     * one to one. */
    UINT64 *table=(UINT64 *)harness_ram(0x1000,0x3000);
    if (!table) return 0;
    memset(table,0,0x3000);
    table[0]=0x2003; table[512+1]=0x40000083; table[512+3]=0x3003;
    table[1024+((STOCK_APIC_BASE>>21)&511)]=(STOCK_APIC_BASE&~UINT64_C(0x1fffff))|0x83;
    table[1024+((W01_CODE_GPA>>21)&511)]=(W01_CODE_GPA&~UINT64_C(0x1fffff))|0x83;
    FIELD(UINT64,Cr3)=0x1000; FIELD(UINT64,Dr6)=0xffff0ff0u; FIELD(UINT64,Pat)=PAT_COLD;
    memcpy(long_state,page0,sizeof long_state);
    for (unsigned k=0;k<2;++k) if (stock_vcpu_ready(&board,&vcpu[k])) return 0;
    for (unsigned i=0;i<14;++i) vcpu[0].frame[i]=UINT64_C(0x1110)*(i+1);
    vcpu[0].apic.tpr=0x20; vcpu[0].msr.slot[StockMsrSlotTscAux]=0x99; vcpu[0].port.refusal="of vCPU 0";
    smp.record[1].life=StockVcpuStarted; smp.record[1].startup_req=1; smp.record[1].startup_vector=9;
    return 1;
}

/* Run vCPU 1 through `exits` scripted exits, to the stop that ends the script
 * or an earlier one. @return 1 when vCPU 0 is as it was. */
static int run(const HarnessExit *script, unsigned exits, int kick_at)
{
    static StockVcpu v0; static UINT8 vmcb0[EFI_PAGE_SIZE]; static UINT64 frame0[14]; static StockSmpIpiVcpu record0;
    memset(at,0,sizeof at);
    kick_before=kick_at; harness_on_entry=look;
    harness_script=script; harness_exits=exits; harness_entries=0;
    v0=vcpu[0]; memcpy(vmcb0,page0,sizeof vmcb0); memcpy(frame0,vcpu[0].frame,sizeof frame0); record0=smp.record[0];
    if (!setjmp(harness_parked)) { (void)stock_run_vcpu(&board,&cpu[1],&vcpu[1]); return 0; }
    v0.words=vcpu[0].words;
    return !memcmp(&v0,&vcpu[0],sizeof v0) && !memcmp(vmcb0,page0,sizeof vmcb0) &&
           !memcmp(frame0,vcpu[0].frame,sizeof frame0) && !memcmp(&record0,&smp.record[0],sizeof record0);
}
static int stopped(const char *reason) { return board.stop.reason && !strcmp(board.stop.reason,reason) && board.stop.vcpu==1; }
/* Every scripted exit was served: the run ends at the entry after them. */
static int served(unsigned exits) { return harness_entries==exits+1 && stopped("INVALID VMCB"); }

/* ---- what the guest did before each exit ---- */
static void set(UINT8 *vmcb, UINT64 *frame, unsigned reg, UINT64 value) { *stock_cpu_gpr(vmcb,frame,reg)=value; }
/* TF, RF and a shadow; DR6 with B0, B1, BD and BT set. */
static void stepping(UINT8 *vmcb) { FIELD(UINT64,Flags)=0x10302; FIELD(UINT32,0x68)=1; FIELD(UINT64,Dr6)=0xffffaff3u; }
static void handler(UINT8 *vmcb, UINT64 *frame) { FIELD(UINT64,Flags)=0x202; set(vmcb,frame,RegA,0); } /* the delivery cleared TF */
static void cut_db(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,0x88)=DB; }
static void cut_gp(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,0x88)=GP; }
static void access(UINT8 *vmcb, UINT64 *frame, UINT8 opcode, UINT8 modrm, UINT64 address)
{
    FIELD(UINT8,0xd0)=2; FIELD(UINT8,0xd1)=opcode; FIELD(UINT8,0xd2)=modrm;
    set(vmcb,frame,RegB,address);
}
static void store_tpr(UINT8 *vmcb, UINT64 *frame, UINT32 value) { access(vmcb,frame,0x89,0x03,STOCK_APIC_BASE+0x80); set(vmcb,frame,RegA,value); }
static void step_cpuid(UINT8 *vmcb, UINT64 *frame) { stepping(vmcb); set(vmcb,frame,RegA,0); }
static void step_in(UINT8 *vmcb, UINT64 *frame) { stepping(vmcb); set(vmcb,frame,RegA,0); set(vmcb,frame,RegD,0x21); }
static void step_store(UINT8 *vmcb, UINT64 *frame) { stepping(vmcb); store_tpr(vmcb,frame,0x30); }
static void step_flash(UINT8 *vmcb, UINT64 *frame) { stepping(vmcb); access(vmcb,frame,0x89,0x03,W01_CODE_GPA); }
static void hlt_step(UINT8 *vmcb, UINT64 *frame) { (void)frame; stepping(vmcb); }
static void hlt_plain(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Flags)=0x10202; FIELD(UINT32,0x68)=1; }
static void msr(UINT8 *vmcb, UINT64 *frame, UINT32 index, UINT64 value)
{ set(vmcb,frame,RegC,index); set(vmcb,frame,RegA,(UINT32)value); set(vmcb,frame,RegD,value>>32); }
static void fs_kept(UINT8 *vmcb, UINT64 *frame) { msr(vmcb,frame,0xc0000100u,FS_KEPT); }
static void fs_refused(UINT8 *vmcb, UINT64 *frame) { msr(vmcb,frame,0xc0000100u,FS_REFUSED); }
static void fs_repaired(UINT8 *vmcb, UINT64 *frame) { msr(vmcb,frame,0xc0000100u,FS_REPAIRED); FIELD(UINT64,Flags)=0x10202; }
static void pat_refused(UINT8 *vmcb, UINT64 *frame) { msr(vmcb,frame,0x277,UINT64_C(0x0207040600070406)); }
static void aux_write(UINT8 *vmcb, UINT64 *frame) { msr(vmcb,frame,0xc0000103u,0x77); }
static void aux_read(UINT8 *vmcb, UINT64 *frame) { msr(vmcb,frame,0xc0000103u,0); }
static void dr_value(UINT8 *vmcb, UINT64 *frame) { FIELD(UINT16,Cs+2)=0xc9b; set(vmcb,frame,RegB,UINT64_C(0xffffffff00002400)); }
static void tpr_subclass(UINT8 *vmcb, UINT64 *frame) { store_tpr(vmcb,frame,0x31); } /* MOV CR8 is intercepted from now on */
static void cr8_value(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,RegB,4); }
static void load_id(UINT8 *vmcb, UINT64 *frame) { access(vmcb,frame,0x8b,0x03,STOCK_APIC_BASE+0x20); set(vmcb,frame,RegA,0); FIELD(UINT64,Flags)=0x10202; }

#define HANDLER {0x72,0,0,2,handler}
#define KICK_EXIT(prepare) {0x61,0,0,0,prepare}

static void wake_vcpu1(void)
{
    vcpu[1].apic.svr=0x1ff;
    stock_smp_ipi_request(&smp.record[1],Vector);
    kick_vcpu1();
}
static int halts(void)
{
    static const HarnessExit stepped[1]={{0x78,0,0,1,hlt_step}}, plain[1]={{0x78,0,0,1,hlt_plain}};
    UINT8 *vmcb=page1;
    row=0; kicked=0;
    CHECK(setup() && run(stepped,1,-1));
    CHECK(harness_entries==1 && stopped("HLT WITH TF") && !vcpu[1].halted);
    CHECK(strstr(harness_serial,"HV:UNH:") && strstr(harness_serial,":V=0000000000000001\r\n"));
    CHECK(FIELD(UINT64,Rip)==RIP1 && FIELD(UINT64,Flags)==0x10302 && FIELD(UINT32,0x68)==1 && FIELD(UINT64,Dr6)==0xffffaff3u);
    row=1;
    CHECK(setup());
    harness_on_sleep=wake_vcpu1;
    CHECK(run(plain,1,-1) && served(1));
    CHECK(at[1].rip==RIP1+1 && at[1].flags==0x202 && !at[1].shadow && !vcpu[1].halted);
    CHECK((at[1].control&StockEvtVIrq) && ((at[1].control&StockEvtVPrio)>>16)==Vector>>4);
    CHECK(vcpu[1].apic.isr[Vector>>5]==1u<<(Vector&31));
    return 0;
}

/* The nested table as the firmware's PEI phase leaves it for the first pinned
 * store: the shadow split, the image window read-only and executable, and the
 * flash executed in place. */
#define SHADOW_BASE UINT64_C(0x1800000)
#define PE_BASE UINT64_C(0x7fc5c000)
static int pe_image(void)
{
    const StockPeStoreSite *s=&stock_pe_store_sites[0];
    const UINT64 window=PE_BASE&~UINT64_C(0x1fffff);
    UINT64 *shadow=w01_table(arena,StockShadowPt), *pe=w01_table(arena,StockPePt);
    StockPeRecord *record=stock_pe_record(arena);
    UINT8 *ram=harness_ram(window,0x200000);
    if (!ram) return 0;
    w01_table(arena,StockShadowInfo)[0]=SHADOW_BASE;
    record->count=1;
    record->image[0].base=record->image[0].exec=PE_BASE;
    record->image[0].end=record->image[0].exec_end=PE_BASE+0x2000;
    for (unsigned i=0;i<512;++i) {
        const UINT64 a=SHADOW_BASE+(UINT64)i*W01Page, b=window+(UINT64)i*W01Page;
        shadow[i]=(stock_ram.backing_pa+a)|(a<SHADOW_BASE+0x8000 ? 5ull : (W01_NX|7ull));
        pe[i]=(stock_ram.backing_pa+b)|(b>=PE_BASE && b<PE_BASE+0x2000 ? 5ull : (W01_NX|7ull));
    }
    w01_table(arena,W01PdRam)[SHADOW_BASE>>21]=(UINTN)w01_page(arena,StockShadowPt)|7ull;
    w01_table(arena,W01PdRam+1)[(PE_BASE>>21)&511]=(UINTN)w01_page(arena,StockPePt)|7ull;
    for (unsigned n=0;n<1024;++n)
        if (stock_xip_frame(W01_FLASH_GPA+n*W01Page)) w01_table(arena,W01PtFlash+n/512)[n%512]&=~W01_NX;
    memcpy(ram+(PE_BASE-window)+s->rip_rva,s->bytes,s->len);
    memset(ram+(PE_BASE-window)+s->dest_rva,0,8);
    image_pin=stock_pe_store_s3_hash; start_rip=PE_BASE+s->rip_rva;
    return stock_npt_owned(page1,arena,FALSE);
}
static UINT64 pe_stored(void)
{
    UINT64 value;
    memcpy(&value,harness_dram()+PE_BASE+stock_pe_store_sites[0].dest_rva,8);
    return value;
}

/* A completed instruction with TF, RF and a shadow: one #DB, in vCPU 1. */
enum { StepCpuid, StepIn, StepApic, StepFlash, StepPe };
static int stepped(void)
{
    static const struct { HarnessExit exit; unsigned length; } step[]={
        {{0x72,0,0,2,step_cpuid},2},
        {{0x7b,(0x21u<<16)|(1u<<9)|(1u<<4)|1u,RIP1+1,0,step_in},1},
        {{0x400,FINAL|6,STOCK_APIC_BASE+0x80,0,step_store},2},
        {{0x400,FINAL|3,W01_CODE_GPA,0,step_flash},2},
        {{0x400,FINAL|3,PE_BASE+0x1000,0,hlt_step},11}};
    for (row=0;row<sizeof step/sizeof step[0];++row) for (kicked=0;kicked<2;++kicked) {
        const HarnessExit plain[2]={step[row].exit,HANDLER}, cut[3]={step[row].exit,KICK_EXIT(cut_db),HANDLER};
        const unsigned exits=kicked ? 3 : 2;
        CHECK(setup() && (row!=StepPe || pe_image()));
        CHECK(run(kicked ? cut : plain,exits,kicked ? 1 : -1));
        CHECK(served(exits) && kicks==(unsigned)kicked);
        for (unsigned n=1;n<exits;++n) {
            CHECK(at[n].event==DB && at[n].rip==start_rip+step[row].length && at[n].dr6==0xffffeff0u);
            CHECK(!at[n].shadow && at[n].flags==0x302);
        }
        CHECK(!at[exits].event);
        CHECK(vcpu[1].apic.tpr==(row==StepApic ? 0x30u : 0u));
        if (row==StepPe) CHECK(pe_stored()==stock_pe_store_sites[0].value);
    }
    return 0;
}

/* A value the board refuses: #GP(0) at the same RIP and the old value. The
 * repaired write restarts with RF set and is stored. */
static int refused(void)
{
    static const HarnessExit plain[3]={{0x7c,1,0,2,fs_kept},{0x7c,1,0,2,fs_refused},{0x7c,1,0,2,fs_repaired}};
    static const HarnessExit cut[4]={{0x7c,1,0,2,fs_kept},{0x7c,1,0,2,fs_refused},KICK_EXIT(cut_gp),{0x7c,1,0,2,fs_repaired}};
    static const HarnessExit pat[1]={{0x7c,1,0,2,pat_refused}};
    row=0;
    for (kicked=0;kicked<2;++kicked) {
        const unsigned exits=kicked ? 4 : 3;
        CHECK(setup() && run(kicked ? cut : plain,exits,kicked ? 2 : -1));
        CHECK(served(exits) && kicks==(unsigned)kicked);
        for (unsigned n=2;n<exits;++n) CHECK(at[n].event==GP && at[n].rip==RIP1+2 && at[n].fs==FS_KEPT);
        CHECK(at[2].exceptions==(STOCK_POLICY_VECTOR2&~(1u<<13))); /* the intercept of #GP is dropped for one entry */
        CHECK(!at[exits].event && at[exits].rip==RIP1+4 && at[exits].fs==FS_REPAIRED);
        CHECK(at[exits].flags==0x202 && at[exits].exceptions==STOCK_POLICY_VECTOR2);
    }
    row=1; kicked=0;
    CHECK(setup() && run(pat,1,-1) && served(1));
    CHECK(at[1].event==GP && at[1].rip==RIP1 && at[1].pat==PAT_COLD);
    return 0;
}

/* An intercepted #GP cuts the delivery of an interrupt: the #GP goes first, and
 * the vector goes back from ISR to IRR, in vCPU 1's local APIC. */
static void vector_arrives(UINT8 *vmcb, UINT64 *frame)
{
    set(vmcb,frame,RegA,0);
    vcpu[1].apic.svr=0x1ff; stock_smp_ipi_request(&smp.record[1],Vector);
}
static void cut_interrupt(UINT8 *vmcb, UINT64 *frame)
{
    (void)frame;
    FIELD(UINT32,IntControl)&=~(UINT32)StockEvtVIrq; /* the processor took the vector */
    FIELD(UINT64,0x88)=UINT64_C(0x80000000)|Vector;
}
static int interrupted_delivery(void)
{
    static const HarnessExit script[2]={{0x72,0,0,2,vector_arrives},{0x4d,0,0,0,cut_interrupt}};
    row=0; kicked=0;
    CHECK(setup() && run(script,2,-1) && served(2));
    CHECK((at[1].control&StockEvtVIrq) && ((at[1].control&StockEvtVPrio)>>16)==Vector>>4);
    CHECK(at[2].event==GP && at[2].rip==RIP1+2);
    CHECK(vcpu[1].apic.irr[Vector>>5]==1u<<(Vector&31) && !vcpu[1].apic.isr[Vector>>5]);
    return 0;
}

/* Registers each vCPU has for itself. */
static int own_registers(void)
{
    static const HarnessExit dr[2]={{0x37,RegB,0,3,dr_value},{0x36,RegB,0,3,dr_value}};
    static const HarnessExit aux[2]={{0x7c,1,0,2,aux_write},{0x7c,0,0,2,aux_read}};
    static const HarnessExit apic[3]={{0x400,FINAL|6,STOCK_APIC_BASE+0x80,0,tpr_subclass},
                                      {0x18,(UINT64_C(1)<<63)|RegB,0,4,cr8_value},
                                      {0x400,FINAL|4,STOCK_APIC_BASE+0x20,0,load_id}};
    row=0; kicked=0;
    CHECK(setup() && run(dr,2,-1) && served(2));
    CHECK(at[1].dr7==0x2400 && at[2].dr6==0x2400 && at[2].rip==RIP1+6);
    row=1;
    CHECK(setup() && run(aux,2,-1) && served(2));
    CHECK(vcpu[1].msr.slot[StockMsrSlotTscAux]==0x77 && at[2].rax==0x77);
    row=2;
    CHECK(setup() && run(apic,3,-1) && served(3));
    CHECK(vcpu[1].apic.tpr==0x40 && (at[2].control&StockEvtVTpr)==4);
    CHECK((UINT32)at[3].rax==0x01000000u && at[3].rip==RIP1+8 && at[3].flags==0x202);
    return 0;
}

int main(void)
{
    if (halts() || stepped() || refused() || interrupted_delivery() || own_registers()) return 1;
    puts("stock run vcpu1: PASS (exits of vCPU 1 of 2: HLT, stepped CPUID, IN, APIC, flash and PE store, refused MSR values, DR, TSC_AUX, CR8, APIC ID, a cut interrupt; events kept over a given-up entry and a cut delivery; vCPU 0 unchanged)");
    return 0;
}
