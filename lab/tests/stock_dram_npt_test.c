/* 64-bit host, from the repository root (no EDK2, media, SVM or VM):
 * cc -std=c11 -O2 -Wall -Wextra -Werror lab/tests/stock_dram_npt_test.c -o stock-npt
 * cl /nologo /std:c11 /O2 /W4 /WX lab\tests\stock_dram_npt_test.c /Fe:stock-npt.exe
 */
#include <stdint.h>
#include <stdio.h>

#define HV_STANDALONE_L2 1
#define HV_W01 1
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
#ifdef _MSC_VER
#include <intrin.h>
#else
/* fixed_vmcb_defaults is not called by this control. */
extern UINT64 __readmsr(unsigned int);
#endif
#include "../../firmware/fixed_vmcb.h"
static UINT8 *stock_scratch;
#include "../../firmware/w01_memory.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); return 1; } } while (0)
_Static_assert(sizeof(UINTN) == 8 && W01Flash == Pages + 5, "no inline scratch reservation");
_Static_assert(StandaloneGuestPages == Pages + 5 + 1024, "control and flash only");
_Alignas(4096) static UINT64 control[StandaloneGuestPages][512];
/* Model only the fixed window supplied by the allocation owner; no other
 * page of its 2 GiB allocation is needed to build or audit the NPT. */
_Alignas(4096) static UINT64 window[32][512];

/* Follow every emitted table link from the root. Check bounds and flags
 * before dereferencing, and compare leaf addresses to independent objects. */
static int walk(const UINT64 *table, unsigned shift, UINT64 prefix, unsigned *leaves)
{
    const UINT64 nx = UINT64_C(1) << 63;
    for (unsigned i = 0; i < 512; ++i) {
        UINT64 entry = table[i], gpa = prefix | ((UINT64)i << shift);
        if (!(entry & 1)) continue;
        if (shift > 12) {
            UINT64 addr = entry & ~UINT64_C(4095);
            CHECK((entry & 4095) == 7 && addr >= (UINTN)control && addr < (UINTN)control[W01Flash]);
            CHECK(!walk((const UINT64 *)(UINTN)addr, shift - 9, gpa, leaves));
        } else if (gpa >= 0x800000 && gpa < 0x820000) {
            CHECK(entry == ((UINTN)window[(gpa - 0x800000) >> 12] | nx | 7));
            ++*leaves;
        } else {
            CHECK(gpa >= 0xffc00000 && gpa <= 0xfffff000);
            UINT64 expected = (UINTN)control[Pages + 5 + ((gpa - 0xffc00000) >> 12)];
            CHECK(entry == (expected | nx | (gpa < 0xffc84000 ? 7u : 5u)));
            ++*leaves;
        }
    }
    return 0;
}

int main(void)
{
    UINT8 *vmcb = (UINT8 *)control;
    stock_scratch = (UINT8 *)window;
    w01_memory(vmcb);
    unsigned leaves = 0;
    CHECK(!walk(control[Pml4], 39, 0, &leaves) && leaves == 32 + 1024);

    /* Six guest-authored pages. The old inline location now contains flash
     * and stays zero, so it cannot accidentally satisfy the identity check. */
    FIELD(UINT64, Cr0) = UINT64_C(0x80000001);
    FIELD(UINT64, GuestEfer) = 1u << 10;
    FIELD(UINT64, Cr4) = 1u << 5;
    FIELD(UINT64, Cr3) = 0x800000;
    window[0][0] = 0x801003;
    for (unsigned gig = 0; gig < 4; ++gig) {
        UINT64 va = ((UINT64)gig << 30) | 0x3ffffff0;
        window[1][gig] = 0x802003 + gig * 4096;
        window[2 + gig][511] = (va & 0xffe00000) | 0x83;
        CHECK(w01_identity(vmcb, va));
        window[2 + gig][511] ^= 2;
        CHECK(!w01_identity(vmcb, va));
        window[2 + gig][511] ^= 2;
    }
    FIELD(UINT64, Rip) = FIELD(UINT64, Info2) = 0xfffffff0;
    FIELD(UINT64, ExitCode) = 0x400;
    FIELD(UINT64, Info1) = (UINT64_C(1) << 32) | 0x11;
    CHECK(w01_fetch(vmcb, 0xfffffff0));
    window[0][0] = (UINTN)control[HostSave] | 3;
    CHECK(!w01_fetch(vmcb, 0xfffffff0));
    puts("stock DRAM NPT: 32 scratch and 1024 flash leaves; fixed-window identity checks passed");
    return 0;
}
