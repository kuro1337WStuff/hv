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
#include "../../firmware/q35_low_ram.h"
static Q35LowRam stock_ram;
#include "../../firmware/w01_memory.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); return 1; } } while (0)
_Static_assert(sizeof(UINTN) == 8 && W01Flash == Pages + 6, "control arena has two low-RAM directories");
_Alignas(4096) static UINT64 control[StandaloneGuestPages][512];
/* Only these six page-table pages are dereferenced by the separate identity
 * check below. The NPT audit treats the synthetic L1-physical frames as numbers. */
_Alignas(4096) static UINT64 window[6][512];

static UINT64 model_pa; /* chosen away from the actual control object, independent of ASLR */
/* Follow every emitted table link from the root. Check bounds and flags
 * before dereferencing, and compare leaf addresses to independent objects. */
static int walk(const UINT64 *table, unsigned shift, UINT64 prefix, unsigned *leaves)
{
    const UINT64 nx = UINT64_C(1) << 63;
    for (unsigned i = 0; i < 512; ++i) {
        UINT64 entry = table[i], gpa = prefix | ((UINT64)i << shift);
        if (!(entry & 1)) continue;
        if (shift == 21 && (entry & 0x80)) {
            CHECK(gpa >= 0x200000 && gpa < 0x80000000);
            CHECK(entry == ((model_pa + gpa) | nx | 0x87));
            *leaves += 512; /* Count represented 4 KiB pages, not entries. */
        } else if (shift > 12) {
            UINT64 addr = entry & ~UINT64_C(4095);
            CHECK((entry & 4095) == 7 && addr >= (UINTN)control && addr < (UINTN)control[W01Flash]);
            CHECK(!walk((const UINT64 *)(UINTN)addr, shift - 9, gpa, leaves));
        } else if (gpa < 0x200000) {
            CHECK(gpa < 0xa0000 || gpa >= 0x100000);
            CHECK(entry == ((model_pa + gpa) | nx | 7));
            ++*leaves;
        } else {
            CHECK(gpa >= 0xffc00000 && gpa <= 0xfffff000);
            UINT64 expected = (UINTN)control[Pages + 6 + ((gpa - 0xffc00000) >> 12)];
            CHECK(entry == (expected | nx | (gpa < 0xffc84000 ? 7u : 5u)));
            ++*leaves;
        }
    }
    return 0;
}

int main(void)
{
    UINT8 *vmcb = (UINT8 *)control;
    model_pa = (UINTN)control < UINT64_C(0x200000000) ? UINT64_C(0x400000000) : UINT64_C(0x100000000);
    CHECK(q35_low_ram_bind(&stock_ram, model_pa, UINT64_C(0x80000000)));
    w01_memory(vmcb);
    unsigned leaves = 0;
    CHECK(!walk(control[Pml4], 39, 0, &leaves) && leaves == 524192 + 1024);

    /* Use the firmware's index/data protocol on the same admitted descriptor
     * that produced these NPTs. CMOS reports DRAM capacity, not the sum of
     * ordinary pages: exclude the PC hole before comparing to the walk. */
    UINT8 lo, hi, b=0xe7;
    CHECK(q35_cmos_out8(&stock_ram, 0x70, 0x34) && q35_cmos_in8(&stock_ram, 0x71, &lo));
    CHECK(q35_cmos_out8(&stock_ram, 0x70, 0xb5) && q35_cmos_in8(&stock_ram, 0x71, &hi));
    const UINT64 capacity=0x1000000ull + ((UINT64)(hi*256u + lo) << 16);
    CHECK(capacity - (0x100000-0xa0000) == (UINT64)(leaves-1024)*4096);
    CHECK(!q35_cmos_out8(&stock_ram, 0x71, 0x34) && !q35_cmos_out8(&stock_ram, 0x72, 0x34));
    CHECK(q35_cmos_in8(&stock_ram, 0x71, &b) && b == 0x7f);
    CHECK(!q35_cmos_in8(&stock_ram, 0x70, &b) && b == 0x7f);
    CHECK(q35_cmos_out8(&stock_ram, 0x70, 0x0a) && !q35_cmos_in8(&stock_ram, 0x71, &b) && b == 0x7f);
    for (UINT8 idx=0x5b; idx<=0x5d; ++idx)
        CHECK(q35_cmos_out8(&stock_ram, 0x70, idx) && q35_cmos_in8(&stock_ram, 0x71, &b) && b == 0);

    Q35LowRam other={0};
    CHECK(!q35_cmos_out8(&other, 0x70, 0x35));
    CHECK(q35_low_ram_bind(&other, model_pa+UINT64_C(0x80000000), UINT64_C(0x80000000)));
    CHECK(q35_cmos_out8(&other, 0x70, 0x35) && q35_cmos_in8(&other, 0x71, &b) && b == 0x7f);
    CHECK(q35_cmos_in8(&stock_ram, 0x71, &b) && b == 0); /* separate BSP latches */
    CHECK(!q35_low_ram_bind(&other, 0, UINT64_C(0x80000000)) && !q35_cmos_in8(&other, 0x71, &b));
    CHECK(q35_low_ram_bind(&other, model_pa, UINT64_C(0x80000000)) && !q35_cmos_in8(&other, 0x71, &b));

    /* Make the fixed 8 MiB guest offset resolve to six real process pages for
     * this host-only identity check. Never dereference the synthetic frame addresses. */
    stock_ram.backing_pa = (UINTN)window - W01RamGpa;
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
    puts("stock DRAM NPT: 524192 data pages and 1024 flash pages, legacy hole absent; identity checks passed");
    return 0;
}
