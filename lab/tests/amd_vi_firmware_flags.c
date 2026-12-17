/* Compile-only check that the AMD-Vi headers build the way firmware\build.cmd
 * builds firmware sources and need nothing from a C library. From the
 * repository root (VS x64 developer prompt), for /O1 (debug) and /O2 (release):
 *
 *   cl /nologo /c /TC /std:c11 /O1 /GS- /Zl /W4 /WX lab\tests\amd_vi_firmware_flags.c /Fobuild\amd_vi_firmware_flags.obj
 *   dumpbin /nologo /symbols build\amd_vi_firmware_flags.obj | findstr /c:"UNDEF" | findstr /c:"External"
 *
 * Success: cl prints only the file name, and the second command prints
 * nothing, or only __ImageBase (a linker-defined symbol that /O2 uses for
 * switch tables): no undefined external such as memset/memcpy. This file includes
 * no libc header on purpose; the entry points are referenced from one
 * exported function so their code is generated rather than discarded.
 * It is not linked into anything and is not a behavioural test.
 */
#include "../../firmware/amd_vi_ivrs.h"
#include "../../firmware/amd_vi_dte.h"
#include "../../firmware/amd_vi_pt.h"
#include "../../firmware/amd_vi_enable.h"

unsigned amd_vi_firmware_flags_probe(const uint8_t *table, size_t available, AmdViIvrs *ivrs, AmdViDte *device_table,
                                     uint64_t *pool, AmdViPtPolicy *policy, AmdViPt *pt, AmdViUnit *unit,
                                     const AmdViEnableConfig *config, const AmdViDteRequest *request)
{
    AmdViDeviceScope scope;
    AmdViDte dte;
    uint32_t size_field = 0;
    uint64_t spa = 0;
    unsigned perms = 0;
    unsigned result = (unsigned)amd_vi_ivrs_parse(table, available, ivrs);
    result += (unsigned)amd_vi_ivrs_find_device(ivrs, 0, 0x0400, &scope);
    result += (unsigned)amd_vi_ivrs_status_name(ivrs->status)[0];
    result += amd_vi_ivinfo_pa_bits(ivrs->ivinfo) + amd_vi_ivinfo_va_bits(ivrs->ivinfo);

    result += (unsigned)amd_vi_dte_build(request, &dte);
    result += (unsigned)amd_vi_devtab_init(device_table, AMD_VI_DEVTAB_MAX_ENTRIES);
    result += (unsigned)amd_vi_devtab_assign(device_table, AMD_VI_DEVTAB_MAX_ENTRIES, 0x0400, request);
    result += (unsigned)amd_vi_devtab_revoke(device_table, AMD_VI_DEVTAB_MAX_ENTRIES, 0x0400);
    result += (unsigned)amd_vi_devtab_size_field(AMD_VI_DEVTAB_MAX_ENTRIES, &size_field);
    result += (unsigned)amd_vi_dte_status_name(AMD_VI_DTE_OK)[0];

    result += (unsigned)amd_vi_pt_policy_init(policy, amd_vi_ivinfo_pa_bits(ivrs->ivinfo));
    result += (unsigned)amd_vi_pt_policy_add_private(policy, 0x100000, 0x100000);
    result += (unsigned)amd_vi_pt_policy_add_ivmd(policy, ivrs, 0, 0x0400);
    result += (unsigned)amd_vi_enable_add_private(config, policy);
    result += (unsigned)amd_vi_pt_init(pt, pool, 0x40000000, 64, 4, 4);
    result += (unsigned)amd_vi_pt_map_unity(pt, policy);
    result += (unsigned)amd_vi_pt_map(pt, policy, 0x10000, 0x80000000u, 0x3000, AMD_VI_PERM_READ | AMD_VI_PERM_WRITE);
    result += (unsigned)amd_vi_pt_unmap(pt, policy, 0x11000, 0x1000);
    result += (unsigned)amd_vi_pt_lookup(pt, 0x10000, &spa, &perms);
    result += (unsigned)amd_vi_pt_status_name(AMD_VI_PT_OK)[0];

    result += (unsigned)amd_vi_enable(unit, config);
    result += (unsigned)amd_vi_sync_device(unit, 0x0400, 7);
    result += (unsigned)amd_vi_sync_pages(unit, 7, 0x11000, 0x1000);
    result += (unsigned)amd_vi_enable_status_name(AMD_VI_ENABLE_OK)[0];
    return result + size_field + (unsigned)spa + perms + (unsigned)dte.q[0];
}
