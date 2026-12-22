/** @file Cold immutable XIP map for the pinned stock RELEASE firmware.
 * The ranges below belong to this exact edk2 build (556dcfb4, run
 * 45867767076). Normal instruction execution, not a reset trace or RIP list.
 */
#ifndef HV_STOCK_FLASH_XIP_H
#define HV_STOCK_FLASH_XIP_H
#include "stock_npt_ownership.h"
#ifndef HV_STOCK_UEFI
#error The ordinary XIP policy is not the W01 fetch diagnostic
#endif

/** Authenticate *both* resident inputs before clearing NX on any flash
 * leaf. Call once with the sole BSP stopped and no DMA. Audit every slot
 * against the retained disjoint L1 allocations first. The boot-selected EFI
 * and its source media must still be independently reviewed. The immutable
 * SEC PE's last .text page (0xfffd6000) holds tables/strings, not cold-path
 * instructions; leave it NX. Keep the ten SEC instruction pages and the
 * separate RAW VTF reset page executable, read-only at 4 KiB granularity
 * (AMD APM vol. 2 §15.25), including for PEI callbacks to SEC.
 * Refusal leaves every PTE and the flush control unchanged. On success,
 * request a full flush for the next entry. Fresh VARS stays RW+NX, all
 * other CODE stays RO+NX; copied PEI execution has its own policy.
 * `vmcb` is the VMCB of the vCPU that enters first, `arena` the control
 * arena with the tables and the staged flash. */
static BOOLEAN stock_flash_xip_cold(UINT8 *vmcb, StockArena *arena)
{
    static const UINT8 code[32]={
        0x0d,0x87,0x02,0xe7,0x44,0xae,0x75,0x2b,0xa7,0x24,0x54,0xa4,0x26,0x13,0xdf,0x0b,
        0xf8,0x2c,0x5a,0x88,0x31,0xfd,0x6e,0xe5,0x2e,0x3c,0x55,0xfa,0x5e,0xa4,0xcf,0xdf};
    static const UINT8 vars[32]={
        0x5d,0x2a,0xc3,0x83,0x37,0x1b,0x40,0x83,0x98,0xac,0xce,0xe7,0xec,0x27,0xc8,0xc0,
        0x9e,0xa5,0xb7,0x4a,0x0d,0xe0,0xce,0xea,0x65,0x13,0x38,0x8b,0x15,0xbe,0x5d,0x1e};
    if (!stock_npt_owned(vmcb,arena,TRUE)) return FALSE;
    UINT8 digest[32], *flash=w01_page(arena,W01Flash);
    hv_sha256(flash,W01VarsBytes,digest);
    for (unsigned i=0;i<32;++i) if (digest[i]!=vars[i]) return FALSE;
    hv_sha256(flash+W01VarsBytes,W01CodeBytes,digest);
    for (unsigned i=0;i<32;++i) if (digest[i]!=code[i]) return FALSE;
    for (UINT32 gpa=STOCK_SEC_XIP_START;gpa<STOCK_SEC_XIP_END;gpa+=W01Page) *w01_code_leaf(arena,gpa)&=~W01_NX;
    *w01_code_leaf(arena,W01_RESET_GPA)&=~W01_NX;
    FIELD(UINT8,TlbControl)=1;
    return TRUE;
}
#endif
