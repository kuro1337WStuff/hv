/* Host-only: every arm of l1-page-pair and l1-page-transition gets past its
 * own check of the VMCB and reaches its first VMRUN with the controls that
 * fixed_vmcb_defaults() writes. The fixtures compare those controls with
 * values of their own, so a new default can stop them before any entry.
 * RunGprGuest is a stand-in that enters nothing: what the guests do, and the
 * second entry of the transition's good arm, are not tested.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\page_fixture_entry_test.c */
#include <stdio.h>
#include <string.h>
#include <intrin.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/stock_npt_types.h"
#define EFI_PAGE_SIZE 4096
typedef UINT64 EFI_PHYSICAL_ADDRESS;
#define __readmsr(index) ((void)(index),(UINT64)0x0007040600070406)
#include "../../firmware/fixed_vmcb.h"
#define HV_STANDALONE_CONTRACT
#define HV_PAGE_PAIR
#include "../../firmware/package.h"
#include "../../firmware/page_transition.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

/* The bytes of page_pair.asm and page_transition.asm, which the cases copy. */
const UINT8 PairStart[]={0xb8,0x40,0xa0,1,0, 0xc7,0,0x38,0x30,0x35,0x50, 0xf4, 0xb8,0,0xa0,1,0, 0xc6,0,0xb6, 0xf4};
const UINT8 PairEnd[]={0};
const UINT8 TransitionSetup[]={0xbf,0,0x80,0,0, 0xc7,7,0xb8,0x4e,0x41,0x52, 0x66,0xc7,0x47,4,0x54,0xf4, 0xf4};
const UINT8 TransitionSetupEnd[]={0};
volatile unsigned linux_vmrun_count;
static _Alignas(4096) UINT8 pages[StandaloneGuestPages*EFI_PAGE_SIZE];
static UINT32 exceptions, intercepts;

void RunGprGuest(UINTN vmcb_pa, UINT64 frame[14])
{
    const UINT8 *vmcb=(const UINT8 *)vmcb_pa;
    (void)frame;
    ++linux_vmrun_count;
    memcpy(&exceptions,vmcb+Exceptions,4); memcpy(&intercepts,vmcb+Intercepts,4);
}
static void pkg_observe(const char *label, UINT64 value) { (void)label; (void)value; }

int main(void)
{
    (void)page_pair_run; (void)transition_run; /* they need the labels of the assembled blobs */
    for (unsigned arm=PairPositive;arm<=PairReadOnly;++arm) {
        linux_vmrun_count=0;
        const char *stop=pair_case(pages,(enum PairArm)arm);
        if (linux_vmrun_count!=1) fprintf(stderr,"pair arm %u: %s\n",arm,stop ? stop : "no stop");
        /* All exceptions but the undefined bits 2 and 9; the NMI by its own intercept. */
        CHECK(linux_vmrun_count==1 && exceptions==0xfffffdfbu && (intercepts&(1u<<1)));
    }
    for (unsigned arm=TrGood;arm<=TrAlias;++arm) {
        linux_vmrun_count=0;
        const char *stop=tr_case(pages,(enum TrArm)arm);
        if (linux_vmrun_count!=1) fprintf(stderr,"transition arm %u: %s\n",arm,stop ? stop : "no stop");
        CHECK(linux_vmrun_count==1 && exceptions==0xfffffdfbu && (intercepts&(1u<<1)));
    }
    puts("page fixture entry: PASS (five pair arms and three transition arms reach their first VMRUN)");
    return 0;
}
