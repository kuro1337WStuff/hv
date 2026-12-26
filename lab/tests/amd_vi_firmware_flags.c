/* Compile-only check that the headers about the IOMMU build the way firmware\build.cmd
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
#define HV_NPT_HOST_TYPES /* ip_map.h's chain uses the firmware's integer names */
#include "../../firmware/amd_vi_ivrs.h"
#include "../../firmware/ip_iommu_start.h" /* and with it ip_iommu_map.h and ip_iommu_walk.h */

unsigned amd_vi_firmware_flags_probe(const uint8_t *table, size_t available, AmdViIvrs *ivrs)
{
    AmdViDeviceScope scope;
    unsigned result = (unsigned)amd_vi_ivrs_parse(table, available, ivrs);
    result += (unsigned)amd_vi_ivrs_find_device(ivrs, 0, 0x0400, &scope);
    result += (unsigned)amd_vi_ivrs_status_name(ivrs->status)[0];
    return result + amd_vi_ivinfo_pa_bits(ivrs->ivinfo) + amd_vi_ivinfo_va_bits(ivrs->ivinfo);
}

const char *ip_iommu_firmware_flags_probe(const IpIommuAsked *asked, const IpIommuBlock *block, IpIommuDemand *demand, StockNptPool *pool,
                                          uint64_t *devices, IpIommuPage page, IpIommu *unit, IpIommuBuffers *buffers, const IpClock *clock,
                                          IpIommuEvent *event)
{
    IpIommuSeen seen;
    uint32_t pages, got;
    IpIommuAnswer answer = ip_iommu_ask(asked, block, demand);
    const char *why = answer.why;
    if (!why) why = ip_iommu_pages(demand->misc, demand->hidden[0].bytes, demand->hiddens, demand->closeds, demand->rings.bytes, &pages);
    if (!why) why = ip_iommu_build(demand, pool, devices);
    if (!why) why = ip_iommu_check(demand, page, pool, &seen).why;
    if (!why) why = ip_iommu_start(unit, demand, page, pool, &seen, demand->registers, buffers, clock).why;
    return why ? why : ip_iommu_event(unit, event, &got);
}
