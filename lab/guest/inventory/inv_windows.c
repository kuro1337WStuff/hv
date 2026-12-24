/** @file
 * What Windows says about the machine: its processor features and system information classes, the firmware's tables and
 * variables, WMI, the memory map in the registry, the measured start, the events of the start, the devices and the volumes.
 *
 * The numbers and structures of the system information classes are those of the phnt headers (ntexapi.h, Winsiderss).
 * A refused or missing source gives `error:<number>`; the number is the NTSTATUS, HRESULT or Windows error of the call.
 */
#define COBJMACROS
#include "inventory.h"

#include <winternl.h>
#include <objbase.h>
#include <oleauto.h>
#include <wbemidl.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <pciprop.h>
#include <powrprof.h>
#include <winevt.h>
#include <string.h>

/* ---- Features, shared page, system information ---- */

typedef NTSTATUS(NTAPI *QueryInformation)(ULONG, void *, ULONG, ULONG *);
typedef NTSTATUS(NTAPI *EnumerateVariables)(ULONG, void *, ULONG *);

static void *ntdll(const char *name)
{
    return (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), name);
}

static void feature_facts(void)
{
    /** The page every process sees at 7FFE0000h. Only fields that stay the same while Windows runs. */
    static const struct {
        const char *name;
        UINT16 at, size;
    } shared[] = {{"build", 0x260, 4}, {"kernel-debugger", 0x2d4, 1}, {"physical-pages", 0x2e8, 4}, {"virtualization-flags", 0x2ed, 1},
                  {"flags", 0x2f0, 4}, {"qpc-frequency", 0x300, 8}, {"system-call", 0x308, 4}, {"processors", 0x3c0, 4},
                  {"groups", 0x3c4, 1}, {"qpc-bypass", 0x3c6, 2}, {"xstate-features", 0x3d8, 8}};
    const BYTE *page = (const BYTE *)0x7ffe0000;
    SYSTEM_INFO si;
    MEMORYSTATUSEX memory = {sizeof memory};
    ULONGLONG installed;
    DWORD size = 0;
    BYTE power[256];
    char key[64];
    for (DWORD f = 0; f < 64; ++f) {
        snprintf(key, sizeof key, "feature.%02lu", f);
        inv_line("fact", key, "%d", IsProcessorFeaturePresent(f) != 0);
    }
    for (unsigned i = 0; i < _countof(shared); ++i) {
        UINT64 value = 0;
        memcpy(&value, page + shared[i].at, shared[i].size);
        snprintf(key, sizeof key, "shared.%s", shared[i].name);
        inv_line("fact", key, "%llX", value);
    }
    inv_line("fact", "xstate.enabled", "%llX", GetEnabledXStateFeatures());
    GetNativeSystemInfo(&si);
    inv_line("fact", "system-info", "arch:%u:page:%lu:level:%u:revision:%04X", si.wProcessorArchitecture, si.dwPageSize,
             si.wProcessorLevel, si.wProcessorRevision);
    if (GlobalMemoryStatusEx(&memory)) inv_line("fact", "memory.usable", "%llX", memory.ullTotalPhys);
    if (GetPhysicallyInstalledSystemMemory(&installed)) inv_line("fact", "memory.installed", "%llX", installed << 10);
    else inv_line("fact", "memory.installed", "error:%lu", GetLastError());
    GetLogicalProcessorInformationEx(RelationAll, NULL, &size);
    BYTE *topology = inv_zalloc(size + 1u, 1);
    if (GetLogicalProcessorInformationEx(RelationAll, (void *)topology, &size)) inv_bytes("topology", topology, size, 256);
    free(topology);
    const LONG status = CallNtPowerInformation(SystemPowerCapabilities, NULL, 0, power, sizeof(SYSTEM_POWER_CAPABILITIES));
    if (status) inv_line("fact", "power.capabilities", "error:%08lX", status);
    else inv_bytes("power.capabilities", power, sizeof(SYSTEM_POWER_CAPABILITIES), 256);
}

/** @c size is the length of the structure; if Windows wants another one, it is asked again with that. @c shown bytes are
 * printed, 0 means all: some end in a pointer that is different in every start. @c pointer is 1 + the offset of a pointer
 * among them, 0 for none: of that only 1 or 0 is printed, for there or null. */
static void information_facts(void)
{
    static const struct {
        const char *name;
        UINT16 number, size, shown, pointer;
    } classes[] = {{"basic", 0, 64, 40}, {"processor", 1, 12, 0}, {"flags", 9, 4, 0}, {"kernel-debugger", 35, 2, 0},
                   {"boot-environment", 90, 32, 0}, {"hypervisor", 91, 16, 0}, {"code-integrity", 103, 8, 0},
                   {"hypervisor-processors", 135, 0, 0}, {"secure-boot-policy", 143, 0, 0}, {"secure-boot", 145, 2, 0},
                   {"kernel-debugger-ex", 149, 3, 0}, {"processor-features", 154, 32, 0}, {"manufacturing", 157, 24, 4},
                   {"hypervisor-detail", 159, 112, 0}, {"tpm", 162, 4, 0}, {"kernel-debugger-flags", 163, 1, 0},
                   {"code-integrity-policy", 164, 0, 0}, {"isolated-user-mode", 165, 16, 0}, {"vsm-protection", 169, 4, 0},
                   {"physical-memory", 184, 24, 0}, {"kernel-va-shadow", 196, 4, 0}, {"hypervisor-shared-page", 197, 8, 0, 1},
                   {"firmware-partition", 200, 0, 0, 1 + 8}, {"speculation-control", 201, 8, 0}, {"dma-guard", 202, 1, 0},
                   {"secure-speculation", 213, 4, 0}, {"shadow-stack", 221, 4, 0}, {"iommu", 233, 16, 4},
                   {"hypervisor-minroot", 234, 0, 0}, {"hypervisor-boot-pages", 235, 0, 0}, {"processor-feature-bits", 250, 16, 0}};
    const QueryInformation query = (QueryInformation)ntdll("NtQuerySystemInformation");
    static union {
        ULONG length;
        BYTE bytes[65536];
        UINT64 align;
    } u;
    for (unsigned i = 0; i < _countof(classes); ++i) {
        char key[64];
        ULONG size = classes[i].size, got = 0;
        NTSTATUS status = 0;
        snprintf(key, sizeof key, "nt.%s", classes[i].name);
        for (int again = 0; again < 2; ++again) {
            memset(&u, 0, sizeof u);
            if (classes[i].number == 103) u.length = size; /* the one class whose structure begins with its length */
            got = 0;
            status = query(classes[i].number, &u, size, &got);
            if ((UINT32)status != 0xc0000004 && (UINT32)status != 0xc0000023) break; /* length mismatch, buffer too small */
            if (!got || got == size || got > sizeof u) break;
            size = got;
        }
        if (classes[i].pointer) {
            UINT64 value;
            memcpy(&value, u.bytes + classes[i].pointer - 1, sizeof value);
            value = value != 0;
            memcpy(u.bytes + classes[i].pointer - 1, &value, sizeof value);
        }
        if (status < 0) inv_line("fact", key, "error:%08lX", status);
        else inv_bytes(key, &u, classes[i].shown && classes[i].shown < size ? classes[i].shown : size, 512);
    }
}

/* ---- Tables and variables of the firmware ---- */

/** SMBIOS as Windows hands it out: 8 bytes of header, then the structures, each with its strings behind it. */
static void smbios_facts(const BYTE *raw, DWORD size)
{
    unsigned seen[256] = {0};
    const BYTE *p = raw + 8, *end = raw + size;
    inv_bytes("smbios.version", raw, 4, 64);
    while (end - p >= 4 && p[1] >= 4 && end - p > p[1]) {
        const BYTE *next = p + p[1];
        char key[32];
        while (next + 1 < end && (next[0] || next[1])) ++next;
        next = next + 2 > end ? end : next + 2;
        snprintf(key, sizeof key, "smbios.type%03u.%02u", p[0], seen[p[0]]++);
        inv_bytes(key, p, (size_t)(next - p), 512);
        p = next;
    }
}

static void table_facts(DWORD provider, const char *name)
{
    DWORD ids[512];
    UINT size = EnumSystemFirmwareTables(provider, ids, sizeof ids);
    char key[64];
    snprintf(key, sizeof key, "firmware.%s", name);
    if (!size || size > sizeof ids) {
        inv_line("fact", key, "error:%lu", GetLastError());
        return;
    }
    inv_bytes(key, ids, size, 2048);
    for (UINT i = 0; i < size / 4; ++i) {
        unsigned before = 0;
        for (UINT j = 0; j < i; ++j) before += ids[j] == ids[i];
        if (before) continue; /* Windows returns the first table of a name for each of them */
        const UINT need = GetSystemFirmwareTable(provider, ids[i], NULL, 0);
        BYTE *table = inv_zalloc(need + 1u, 1);
        const UINT got = GetSystemFirmwareTable(provider, ids[i], table, need);
        if (provider == 'ACPI') snprintf(key, sizeof key, "firmware.%s.%.4s", name, (const char *)&ids[i]);
        else snprintf(key, sizeof key, "firmware.%s.%08lX", name, ids[i]);
        if (!got || got > need) inv_line("fact", key, "error:%lu", GetLastError());
        else inv_bytes(key, table, got, 0);
        if (provider == 'RSMB' && got > 8 && got <= need) smbios_facts(table, got);
        free(table);
    }
}

/** All firmware variables, BootCurrent, BootOrder, BootNext and every Boot#### among them. Needs the privilege
 * SeSystemEnvironmentPrivilege, which only an administrator can enable. */
static void variable_facts(void)
{
    typedef struct {
        ULONG next, value_at, value_size, attributes;
        GUID vendor;
        WCHAR name[1];
    } Variable;
    const EnumerateVariables enumerate = (EnumerateVariables)ntdll("NtEnumerateSystemEnvironmentValuesEx");
    FIRMWARE_TYPE type = FirmwareTypeUnknown;
    TOKEN_PRIVILEGES want = {1};
    HANDLE token;
    ULONG size = 0;
    NTSTATUS status;
    GetFirmwareType(&type);
    inv_line("fact", "efi.firmware-type", "%d", type);
    want.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token)) {
        if (LookupPrivilegeValueW(NULL, L"SeSystemEnvironmentPrivilege", &want.Privileges[0].Luid))
            AdjustTokenPrivileges(token, FALSE, &want, 0, NULL, NULL);
        CloseHandle(token);
    }
    status = enumerate(2, NULL, &size); /* 2: names and values */
    BYTE *all = inv_zalloc(size + 1u, 1);
    if (size) status = enumerate(2, all, &size);
    inv_line("fact", "efi.variables", status ? "error:%08lX" : "ok", status);
    for (const BYTE *p = all; !status && size;) {
        const Variable *v = (const Variable *)p;
        char key[InvUtf8Room + 32];
        snprintf(key, sizeof key, "efi.%08lX.%s", v->vendor.Data1, inv_utf8(v->name));
        inv_bytes(key, p + v->value_at, v->value_size, 600);
        if (!v->next) break;
        p += v->next;
    }
    free(all);
}

/* ---- Registry ---- */

static void registry_value(HKEY root, const wchar_t *path, const wchar_t *name, const char *key)
{
    BYTE data[4096];
    DWORD type = 0, size = sizeof data - 4;
    const LSTATUS status = RegGetValueW(root, path, name, RRF_RT_ANY | RRF_NOEXPAND, &type, data, &size);
    if (status) inv_line("fact", key, "error:%ld", status);
    else if (type == REG_SZ || type == REG_EXPAND_SZ) inv_line("fact", key, "%s", inv_utf8((wchar_t *)data));
    else inv_bytes(key, data, size, 256);
}

/** The memory map Windows got from its loader. Our block lies in a range that is reserved there and missing in the
 * physical memory. One line for each range, with its first address in the key, so that a new range moves no other line. */
static void range_facts(const wchar_t *branch, const wchar_t *value, const char *name)
{
    wchar_t path[128];
    DWORD size = 0;
    char key[80];
    UINT64 total = 0;
    unsigned ranges = 0;
    swprintf(path, _countof(path), L"HARDWARE\\RESOURCEMAP\\System Resources\\%ls", branch);
    LSTATUS status = RegGetValueW(HKEY_LOCAL_MACHINE, path, value, RRF_RT_ANY, NULL, NULL, &size);
    BYTE *list = inv_zalloc(size + 1u, 1);
    if (!status) status = RegGetValueW(HKEY_LOCAL_MACHINE, path, value, RRF_RT_ANY, NULL, list, &size);
    snprintf(key, sizeof key, "map.%s", name);
    if (status) {
        inv_line("fact", key, "error:%ld", status);
        free(list);
        return;
    }
    /* CM_RESOURCE_LIST: a count, then for each bus 8 bytes, version and revision (4), a count, and 20 bytes for each
     * range: type, share, flags (2), start (8), length (4). Type 7 has the length in units that the flags name. */
    const UINT32 buses = size >= 4 ? *(UINT32 *)list : 0;
    const BYTE *p = list + 4, *end = list + size;
    for (UINT32 b = 0; b < buses && end - p >= 16; ++b) {
        const UINT32 count = *(const UINT32 *)(p + 12);
        p += 16;
        for (UINT32 i = 0; i < count && end - p >= 20; ++i, p += 20) {
            UINT64 start, length = *(const UINT32 *)(p + 12);
            const UINT16 flags = *(const UINT16 *)(p + 2);
            char line[120];
            memcpy(&start, p + 4, sizeof start);
            if (p[0] == 7) length <<= flags & 0x200 ? 8 : flags & 0x400 ? 16 : flags & 0x800 ? 32 : 0;
            snprintf(line, sizeof line, "map.%s.%012llX", name, start);
            inv_line("fact", line, "%012llX:type:%u:flags:%04X", start + length, p[0], flags);
            total += length;
            ++ranges;
        }
    }
    inv_line("fact", key, "ranges:%u:bytes:%llX", ranges, total);
    free(list);
}

static void registry_facts(void)
{
    static const wchar_t *const processor[] = {L"~MHz", L"FeatureSet", L"Identifier", L"Update Revision", L"Previous Update Revision",
                                               L"Update Status", L"Platform Specific Field 1", L"ProcessorNameString"};
    static const struct {
        const wchar_t *path, *name;
        const char *key;
    } values[] = {{L"SYSTEM\\CurrentControlSet\\Control", L"SystemStartOptions", "boot.start-options"},
                  {L"SYSTEM\\CurrentControlSet\\Control", L"FirmwareBootDevice", "boot.firmware-device"},
                  {L"SYSTEM\\CurrentControlSet\\Control", L"SystemBootDevice", "boot.system-device"},
                  {L"SYSTEM\\CurrentControlSet\\Control\\SecureBoot\\State", L"UEFISecureBootEnabled", "boot.secure-boot"},
                  {L"HARDWARE\\DESCRIPTION\\System", L"SystemBiosVersion", "description.bios"},
                  {L"HARDWARE\\DESCRIPTION\\System", L"Capabilities", "description.capabilities"},
                  {L"HARDWARE\\DESCRIPTION\\System", L"BootArchitecture", "description.boot-architecture"},
                  {L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"SystemProductName", "description.product"}};
    char key[160];
    range_facts(L"Physical Memory", L".Translated", "physical");
    range_facts(L"Loader Reserved", L".Raw", "loader-reserved");
    range_facts(L"Reserved", L".Translated", "reserved");
    for (unsigned i = 0; i < _countof(values); ++i) registry_value(HKEY_LOCAL_MACHINE, values[i].path, values[i].name, values[i].key);
    /* The time that Windows ascribes to the firmware. It is another one in every start. */
    DWORD post = 0, post_size = sizeof post;
    const LSTATUS no_post = RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power",
                                         L"FwPOSTTime", RRF_RT_REG_DWORD, NULL, &post, &post_size);
    inv_line("time", "firmware.post-ms", no_post ? "error:%lu" : "%lu", no_post ? (DWORD)no_post : post);
    InvText *text = inv_zalloc(inv_cpus, sizeof *text);
    for (unsigned v = 0; v < _countof(processor); ++v) {
        for (unsigned cpu = 0; cpu < inv_cpus; ++cpu) {
            wchar_t path[96];
            BYTE data[160] = {0};
            DWORD type, size = 64;
            int n = 0;
            swprintf(path, _countof(path), L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\%u", cpu);
            LSTATUS status = RegGetValueW(HKEY_LOCAL_MACHINE, path, processor[v], RRF_RT_ANY, &type, data, &size);
            char *to = text[cpu].text;
            if (status == ERROR_MORE_DATA) {
                size = sizeof data - 2;
                status = RegGetValueW(HKEY_LOCAL_MACHINE, path, processor[v], RRF_RT_ANY, &type, data, &size);
            }
            if (status) snprintf(to, sizeof text->text, "error:%ld", status);
            else if (type == REG_SZ) snprintf(to, sizeof text->text, "%s", inv_utf8((wchar_t *)data));
            else for (DWORD i = 0; i < size; ++i) n += snprintf(to + n, sizeof text->text - n, "%02X", data[i]);
        }
        snprintf(key, sizeof key, "description.cpu.%s", inv_utf8(processor[v]));
        inv_emit(key, text, 1);
    }
    free(text);
}

/* ---- Measured start ---- */

typedef struct {
    UINT32 version, flags; /* TBS_CONTEXT_PARAMS2, flags 4: TPM 2.0 */
} TbsParameters;
typedef UINT32(WINAPI *TbsCreate)(const TbsParameters *, void **);
typedef UINT32(WINAPI *TbsLog)(void *, BYTE *, UINT32 *);
typedef UINT32(WINAPI *TbsSubmit)(void *, UINT32, UINT32, const BYTE *, UINT32, BYTE *, UINT32 *);

static UINT32 le32(const BYTE *p) { return p[0] | p[1] << 8 | p[2] << 16 | (UINT32)p[3] << 24; }
static UINT16 le16(const BYTE *p) { return (UINT16)(p[0] | p[1] << 8); }

/** The log of the firmware and the loader: one line for each measurement, counted for each PCR. An image that started
 * another one adds a line to PCR 4. */
static void measured_log(const BYTE *log, UINT32 size)
{
    unsigned seen[32] = {0};
    UINT16 algorithm[16], digest[16];
    unsigned algorithms = 0;
    const BYTE *p = log, *end = log + size;
    if (size < 32) return;
    if (size >= 60 && !memcmp(p + 32, "Spec ID Event03", 16)) {
        const UINT32 n = le32(p + 32 + 24);
        for (UINT32 i = 0; i < n && i < 16 && p + 60 + 4 * i + 4 <= end; ++i) {
            algorithm[i] = le16(p + 60 + 4 * i);
            digest[i] = le16(p + 62 + 4 * i);
            algorithms = i + 1;
        }
        p += 32 + le32(p + 28);
    }
    while (end - p >= 12) {
        const UINT32 pcr = le32(p), type = le32(p + 4);
        char key[32], text[80];
        const BYTE *best = p + 8;
        UINT32 best_size = 20;
        if (pcr >= 32) break;
        if (algorithms) {
            const UINT32 count = le32(p + 8);
            p += 12;
            for (UINT32 i = 0; i < count && end - p > 2; ++i) {
                UINT32 length = 0;
                for (unsigned a = 0; a < algorithms; ++a)
                    if (algorithm[a] == le16(p)) length = digest[a];
                if (!length || (UINT32)(end - p) < 2 + length) return;
                best = p + 2;
                best_size = length;
                p += 2 + length;
            }
        } else p += 28;
        if (end - p < 4 || (UINT32)(end - p - 4) < le32(p) || best + best_size > end) return;
        snprintf(key, sizeof key, "tcg.pcr%02u.%03u", pcr, seen[pcr]++);
        for (UINT32 i = 0; i < best_size && i < 32; ++i) snprintf(text + 2 * i, 3, "%02X", best[i]);
        inv_line("fact", key, "type:%08X:bytes:%u:%s", type, le32(p), text);
        p += 4 + le32(p);
    }
}

static void measured_facts(void)
{
    /* TPM2_PCR_Read of one SHA-256 register. Byte 17 to 19 are the bit map. */
    static const BYTE read[] = {0x80, 1, 0, 0, 0, 20, 0, 0, 1, 0x7e, 0, 0, 0, 1, 0, 0x0b, 3, 0, 0, 0};
    const TbsParameters want = {2, 4};
    const HMODULE tbs = LoadLibraryExW(L"tbs.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    void *context = NULL;
    UINT32 size = 0;
    if (!tbs) {
        inv_line("fact", "tpm", "error:%lu", GetLastError());
        return;
    }
    const TbsCreate create = (TbsCreate)(void *)GetProcAddress(tbs, "Tbsi_Context_Create");
    const TbsLog get_log = (TbsLog)(void *)GetProcAddress(tbs, "Tbsi_Get_TCG_Log");
    const TbsSubmit submit = (TbsSubmit)(void *)GetProcAddress(tbs, "Tbsip_Submit_Command");
    UINT32 status = create && get_log && submit ? create(&want, &context) : ERROR_PROC_NOT_FOUND;
    inv_line("fact", "tpm", status ? "error:%08X" : "ok", status);
    if (status) return;
    status = get_log(context, NULL, &size);
    BYTE *log = inv_zalloc(size + 1u, 1);
    if (!status) status = get_log(context, log, &size);
    inv_line("fact", "tcg.log", status ? "error:%08X" : "ok", status);
    if (!status) measured_log(log, size);
    free(log);
    for (unsigned pcr = 0; pcr < 16; ++pcr) {
        BYTE command[sizeof read], answer[512];
        char key[32];
        UINT32 got = sizeof answer;
        memcpy(command, read, sizeof read);
        command[17 + pcr / 8] = (BYTE)(1 << pcr % 8);
        snprintf(key, sizeof key, "tpm.pcr%02u", pcr);
        status = submit(context, 0, 200, command, sizeof command, answer, &got);
        if (status || got < 62) inv_line("fact", key, "error:%08X:bytes:%u", status, got);
        else inv_bytes(key, answer + got - 32, 32, 32);
    }
}

/* ---- Events of the start ---- */

typedef struct {
    char key[160];
    unsigned count;
} Seen;

static int start_provider(const char *name)
{
    static const char *const of[] = {"Microsoft-Windows-Kernel-", "Microsoft-Windows-HAL", "Microsoft-Windows-Hyper-V-Hypervisor",
                                     "Microsoft-Windows-IsolatedUserMode", "Microsoft-Windows-DeviceGuard", "Microsoft-Windows-TPM",
                                     "Microsoft-Windows-WHEA", "Microsoft-Windows-BitLocker", "Microsoft-Windows-Wininit", "TPM", "ACPI",
                                     "pci", "Serial", "EventLog"};
    for (unsigned i = 0; i < _countof(of); ++i)
        if (!_strnicmp(name, of[i], strlen(of[i]))) return 1;
    return 0;
}

/** Copies the text of attribute or element content that follows @p before, up to @p until. */
static void cut(const char *xml, const char *before, char until, char *to, size_t room)
{
    const char *p = strstr(xml, before);
    size_t n = 0;
    if (p) for (p += strlen(before); p[n] && p[n] != until && n + 1 < room; ++n) to[n] = p[n];
    to[n] = 0;
}

/** Events of one log from 30 s before to 120 s after the start of Windows, so that a later run finds the same. */
static void log_events(const wchar_t *log, const SYSTEMTIME *from, const SYSTEMTIME *to, Seen *seen, unsigned most)
{
    wchar_t query[320];
    EVT_HANDLE event;
    DWORD got;
    char key[320];
    snprintf(key, sizeof key, "events.%s", inv_utf8(log));
    swprintf(query, _countof(query),
             L"*[System[TimeCreated[@SystemTime>='%04u-%02u-%02uT%02u:%02u:%02uZ' and @SystemTime<='%04u-%02u-%02uT%02u:%02u:%02uZ']]]",
             from->wYear, from->wMonth, from->wDay, from->wHour, from->wMinute, from->wSecond, to->wYear, to->wMonth, to->wDay,
             to->wHour, to->wMinute, to->wSecond);
    const EVT_HANDLE result = EvtQuery(NULL, log, query, EvtQueryChannelPath | EvtQueryForwardDirection);
    if (!result) {
        inv_line("fact", key, "error:%lu", GetLastError());
        return;
    }
    unsigned count = 0;
    while (EvtNext(result, 1, &event, INFINITE, 0, &got) && got) {
        char provider[100], id_text[60];
        const char *id, *data;
        DWORD used = 0, properties;
        EvtRender(NULL, event, EvtRenderEventXml, 0, NULL, &used, &properties);
        wchar_t *wide = inv_zalloc(used + sizeof *wide, 1);
        const size_t room = 3 * (used / sizeof *wide) + 1; /* one UTF-16 unit is at most three bytes */
        char *xml = inv_zalloc(room, 1);
        const BOOL rendered = EvtRender(NULL, event, EvtRenderEventXml, used, wide, &used, &properties);
        const DWORD error = rendered ? 0 : GetLastError();
        EvtClose(event);
        if (rendered) WideCharToMultiByte(CP_UTF8, 0, wide, -1, xml, (int)room, NULL, NULL);
        else inv_line("fact", "event", "error:%lu", error);
        free(wide);
        cut(xml, "<Provider Name='", '\'', provider, sizeof provider);
        cut(xml, "<EventID", '<', id_text, sizeof id_text);
        id = strchr(id_text, '>');
        if (!id || !start_provider(provider)) {
            free(xml);
            continue;
        }
        snprintf(key, sizeof key, "event.%s.%s", provider, id + 1);
        unsigned k = 0;
        while (k < most - 1 && seen[k].count && strcmp(seen[k].key, key)) ++k;
        snprintf(seen[k].key, sizeof seen[k].key, "%s", key);
        snprintf(key, sizeof key, "%s.%02u", seen[k].key, seen[k].count++);
        data = strstr(xml, "<EventData");
        if (!data) data = strstr(xml, "<UserData");
        inv_line("fact", key, "%s", data ? data : "");
        free(xml);
        ++count;
    }
    snprintf(key, sizeof key, "events.%s", inv_utf8(log));
    inv_line("fact", key, "%u", count);
    EvtClose(result);
}

static void event_facts(void)
{
    enum { MostKinds = 512 };
    const QueryInformation query = (QueryInformation)ntdll("NtQuerySystemInformation");
    struct {
        INT64 boot, now, bias;
        BYTE rest[24];
    } time;
    ULONG got;
    SYSTEMTIME from, to;
    Seen *seen = inv_zalloc(MostKinds, sizeof *seen);
    const NTSTATUS status = query(3, &time, sizeof time, &got); /* SystemTimeOfDayInformation */
    if (status) {
        inv_line("fact", "events", "error:%08lX", status);
    } else {
        const INT64 first = time.boot - 30 * 10000000ll, last = time.boot + 120 * 10000000ll;
        FileTimeToSystemTime((const FILETIME *)&first, &from);
        FileTimeToSystemTime((const FILETIME *)&last, &to);
        log_events(L"System", &from, &to, seen, MostKinds);
        log_events(L"Microsoft-Windows-Kernel-Boot/Operational", &from, &to, seen, MostKinds);
        log_events(L"Microsoft-Windows-Hyper-V-Hypervisor-Operational", &from, &to, seen, MostKinds);
        log_events(L"Microsoft-Windows-Hyper-V-Hypervisor-Admin", &from, &to, seen, MostKinds);
    }
    free(seen);
}

/* ---- Devices ---- */

static void device_text(DEVINST device, const DEVPROPKEY *what, char to[InvUtf8Room])
{
    wchar_t wide[4096];
    DEVPROPTYPE type;
    ULONG size = sizeof wide;
    const CONFIGRET status = CM_Get_DevNode_PropertyW(device, what, &type, (BYTE *)wide, &size, 0);
    if (status == CR_NO_SUCH_VALUE) snprintf(to, InvUtf8Room, "none");
    else if (status) snprintf(to, InvUtf8Room, "error:%lu", status);
    else if (type == DEVPROP_TYPE_UINT32) snprintf(to, InvUtf8Room, "%X", *(UINT32 *)wide);
    else snprintf(to, InvUtf8Room, "%s", inv_utf8(wide)); /* of a list the first entry */
}

/** Memory, port and bus ranges in one line, interrupts in another: Windows hands those out anew in every start. */
static void resource_facts(DEVINST device, const char *path)
{
    enum { Room = 131072, Longest = 64 }; /* a device has at most 2048 interrupts */
    static char ranges[Room], irqs[Room];
    LOG_CONF conf;
    RES_DES at, next;
    RESOURCEID kind;
    char key[InvUtf8Room + 32];
    int n = 0, q = 0;
    ranges[0] = irqs[0] = 0;
    if (CM_Get_First_Log_Conf(&conf, device, ALLOC_LOG_CONF) != CR_SUCCESS) return;
    at = (RES_DES)conf;
    for (CONFIGRET more = CM_Get_Next_Res_Des(&next, at, ResType_All, &kind, 0); more == CR_SUCCESS;
         more = CM_Get_Next_Res_Des(&next, at, ResType_All, &kind, 0)) {
        union {
            MEM_RESOURCE memory;
            MEM_LARGE_RESOURCE large;
            IO_RESOURCE port;
            BUSNUMBER_RESOURCE bus;
            IRQ_RESOURCE irq;
            BYTE room[1024];
        } u;
        if (at != (RES_DES)conf) CM_Free_Res_Des_Handle(at);
        at = next;
        const CONFIGRET status = CM_Get_Res_Des_Data(at, &u, sizeof u, 0);
        if (n > Room - Longest || q > Room - Longest) {
            n += snprintf(ranges + n, sizeof ranges - n, ":cut");
            break;
        }
        if (status) n += snprintf(ranges + n, sizeof ranges - n, ":error:%lu", status);
        else if (kind == ResType_Mem)
            n += snprintf(ranges + n, sizeof ranges - n, ":mem:%llX-%llX", u.memory.MEM_Header.MD_Alloc_Base, u.memory.MEM_Header.MD_Alloc_End);
        else if (kind == ResType_MemLarge)
            n += snprintf(ranges + n, sizeof ranges - n, ":mem:%llX-%llX", u.large.MEM_LARGE_Header.MLD_Alloc_Base,
                          u.large.MEM_LARGE_Header.MLD_Alloc_End);
        else if (kind == ResType_IO)
            n += snprintf(ranges + n, sizeof ranges - n, ":io:%llX-%llX", u.port.IO_Header.IOD_Alloc_Base, u.port.IO_Header.IOD_Alloc_End);
        else if (kind == ResType_BusNumber)
            n += snprintf(ranges + n, sizeof ranges - n, ":bus:%lX-%lX", u.bus.BusNumber_Header.BUSD_Alloc_Base,
                          u.bus.BusNumber_Header.BUSD_Alloc_End);
        else if (kind == ResType_IRQ) q += snprintf(irqs + q, sizeof irqs - q, ":%lX", u.irq.IRQ_Header.IRQD_Alloc_Num);
    }
    if (at != (RES_DES)conf) CM_Free_Res_Des_Handle(at);
    CM_Free_Log_Conf_Handle(conf);
    snprintf(key, sizeof key, "pci.%s.ranges", path);
    inv_line("fact", key, "%s", ranges[0] ? ranges + 1 : "none");
    snprintf(key, sizeof key, "pci.%s.interrupts", path);
    inv_line("fact", key, "%s", irqs[0] ? irqs + 1 : "none");
}

/** Every present device by its instance ID, and for PCI by its place: ports and bridges show whether something below
 * them is missing, by their bus numbers, windows, link and number of children. */
static void device_facts(void)
{
    const HDEVINFO set = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    SP_DEVINFO_DATA info = {sizeof info};
    unsigned count = 0, pci = 0;
    if (set == INVALID_HANDLE_VALUE) {
        inv_line("fact", "devices", "error:%lu", GetLastError());
        return;
    }
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &info); ++i, ++count) {
        const DEVINST d = info.DevInst;
        wchar_t wide[MAX_DEVICE_ID_LEN];
        char id[InvUtf8Room + 32], service[InvUtf8Room], parts[6][InvUtf8Room];
        ULONG state = 0, problem = 0;
        DEVINST child;
        unsigned children = 0;
        if (CM_Get_Device_IDW(d, wide, _countof(wide), 0) != CR_SUCCESS) continue;
        CM_Get_DevNode_Status(&state, &problem, d, 0);
        device_text(d, &DEVPKEY_Device_Service, service);
        snprintf(id, sizeof id, "device.%s", inv_utf8(wide));
        inv_line("fact", id, "service:%s:problem:%lu", service, problem);
        if (_wcsnicmp(wide, L"PCI\\", 4)) continue;
        ++pci;
        for (CONFIGRET more = CM_Get_Child(&child, d, 0); more == CR_SUCCESS; more = CM_Get_Sibling(&child, child, 0)) ++children;
        device_text(d, &DEVPKEY_Device_LocationPaths, parts[0]);
        device_text(d, &DEVPKEY_PciDevice_DeviceType, parts[1]);
        device_text(d, &DEVPKEY_PciDevice_CurrentLinkSpeed, parts[2]);
        device_text(d, &DEVPKEY_PciDevice_CurrentLinkWidth, parts[3]);
        device_text(d, &DEVPKEY_Device_Address, parts[4]);
        device_text(d, &DEVPKEY_Device_BusNumber, parts[5]);
        snprintf(id, sizeof id, "pci.%s", parts[0]);
        inv_line("fact", id, "%s:bus:%s:address:%s:type:%s:children:%u:problem:%lu", inv_utf8(wide), parts[5], parts[4], parts[1],
                 children, problem);
        snprintf(id, sizeof id, "pci.%s.link", parts[0]);
        inv_line("fact", id, "speed:%s:width:%s", parts[2], parts[3]);
        resource_facts(d, parts[0]);
    }
    SetupDiDestroyDeviceInfoList(set);
    inv_line("fact", "devices", "%u", count);
    inv_line("fact", "devices.pci", "%u", pci);
}

/* ---- Volumes ---- */

/** The names in the root of a volume, separated by a character that no name can hold. */
static void root_facts(const wchar_t *volume, const char *key)
{
    wchar_t all[80];
    WIN32_FIND_DATAW entry;
    size_t n = 0, room = 65536;
    swprintf(all, _countof(all), L"%ls*", volume);
    const HANDLE find = FindFirstFileW(all, &entry);
    if (find == INVALID_HANDLE_VALUE) {
        inv_line("fact", key, "error:%lu", GetLastError());
        return;
    }
    char *names = inv_zalloc(room, 1);
    do {
        if (!wcscmp(entry.cFileName, L".") || !wcscmp(entry.cFileName, L"..")) continue;
        if (room - n < InvUtf8Room + 1) {
            char *more = inv_zalloc(room *= 2, 1);
            memcpy(more, names, n);
            free(names);
            names = more;
        }
        n += (size_t)snprintf(names + n, room - n, "/%s", inv_utf8(entry.cFileName));
    } while (FindNextFileW(find, &entry));
    FindClose(find);
    inv_line("fact", key, "%s", n ? names + 1 : "empty");
    free(names);
}

/** Every volume by its letter, or by its identifier if it has none. The medium our loader came from is one, if it is
 * still there. */
static void volume_facts(void)
{
    wchar_t name[64];
    unsigned count = 0;
    const UINT mode = SetErrorMode(SEM_FAILCRITICALERRORS); /* no question for a medium */
    const HANDLE find = FindFirstVolumeW(name, _countof(name));
    if (find == INVALID_HANDLE_VALUE) {
        inv_line("fact", "volumes", "error:%lu", GetLastError());
        SetErrorMode(mode);
        return;
    }
    do {
        wchar_t path[MAX_PATH + 1] = L"", label[MAX_PATH + 1], format[MAX_PATH + 1];
        DWORD serial, longest, flags, got;
        char key[64];
        const UINT type = GetDriveTypeW(name);
        if (GetVolumePathNamesForVolumeNameW(name, path, _countof(path), &got) && wcslen(path) == 3)
            snprintf(key, sizeof key, "volume.%c", (char)path[0]);
        else snprintf(key, sizeof key, "volume.%.38s", inv_utf8(name + 10)); /* behind \\?\Volume */
        if (GetVolumeInformationW(name, label, _countof(label), &serial, &longest, &flags, format, _countof(format)))
            inv_line("fact", key, "type:%u:file-system:%s:label:%s:serial:%08lX:flags:%08lX", type, inv_utf8(format), inv_utf8(label),
                     serial, flags);
        else inv_line("fact", key, "type:%u:error:%lu", type, GetLastError());
        strcat(key, ".root");
        root_facts(name, key);
        ++count;
    } while (FindNextVolumeW(find, name, _countof(name)));
    FindVolumeClose(find);
    SetErrorMode(mode);
    inv_line("fact", "volumes", "%u", count);
}

/* ---- WMI ---- */

/** A provider that hangs must not hang the program: no answer may take longer than OneWait, all together AllWait. */
enum { OneWait = 30000, AllWait = 180000 };
static UINT64 wmi_end;

static void wmi_value(const char *key, VARIANT *v)
{
    VARIANT text;
    if (v->vt == VT_NULL || v->vt == VT_EMPTY) {
        inv_line("fact", key, "null");
    } else if (v->vt == (VT_ARRAY | VT_I4)) {
        LONG low = 0, high = -1, item;
        SafeArrayGetLBound(v->parray, 1, &low);
        SafeArrayGetUBound(v->parray, 1, &high);
        const size_t room = 12 * (size_t)(high - low + 1) + 1; /* ":-2147483648" */
        char *all = inv_zalloc(room, 1);
        int n = 0;
        for (LONG i = low; i <= high; ++i)
            if (SUCCEEDED(SafeArrayGetElement(v->parray, &i, &item))) n += snprintf(all + n, room - n, ":%ld", item);
        inv_line("fact", key, "%s", n ? all + 1 : "none");
        free(all);
    } else {
        VariantInit(&text);
        const HRESULT hr = VariantChangeType(&text, v, VARIANT_ALPHABOOL, VT_BSTR);
        if (FAILED(hr)) inv_line("fact", key, "type:%04X", v->vt);
        else inv_line("fact", key, "%s", text.bstrVal ? inv_utf8(text.bstrVal) : "");
        VariantClear(&text);
    }
}

static LONG wmi_wait(void)
{
    const UINT64 now = GetTickCount64();
    return now >= wmi_end ? 0 : wmi_end - now < OneWait ? (LONG)(wmi_end - now) : OneWait;
}

/** One query. @p properties NULL: only the number of instances. */
static void wmi_class(IWbemServices *services, const wchar_t *class_name, const wchar_t *const *properties)
{
    IEnumWbemClassObject *found = NULL;
    IWbemClassObject *object;
    ULONG got;
    unsigned count = 0;
    wchar_t text[128];
    char key[200];
    swprintf(text, _countof(text), L"SELECT * FROM %ls", class_name);
    BSTR query = SysAllocString(text), language = SysAllocString(L"WQL");
    HRESULT hr = IWbemServices_ExecQuery(services, language, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &found);
    while (SUCCEEDED(hr) && (hr = IEnumWbemClassObject_Next(found, wmi_wait(), 1, &object, &got)) == WBEM_S_NO_ERROR && got) {
        for (unsigned i = 0; properties && properties[i]; ++i) {
            VARIANT v;
            VariantInit(&v);
            snprintf(key, sizeof key, "wmi.%s.%02u.%s", inv_utf8(class_name), count, inv_utf8(properties[i]));
            if (SUCCEEDED(IWbemClassObject_Get(object, properties[i], 0, &v, NULL, NULL))) wmi_value(key, &v);
            VariantClear(&v);
        }
        IWbemClassObject_Release(object);
        ++count;
    }
    snprintf(key, sizeof key, "wmi.%s", inv_utf8(class_name));
    if (FAILED(hr) || hr == WBEM_S_TIMEDOUT) inv_line("fact", key, "error:%08lX", hr);
    else inv_line("fact", key, "instances:%u", count);
    if (found) IEnumWbemClassObject_Release(found);
    SysFreeString(query);
    SysFreeString(language);
}

#define LIST(...) (const wchar_t *const[]) { __VA_ARGS__, NULL }

static IWbemServices *wmi_connect(IWbemLocator *locator, const wchar_t *space, const char *key)
{
    IWbemServices *services = NULL;
    BSTR name = SysAllocString(space);
    /* The flag limits the call to two minutes. */
    HRESULT hr = IWbemLocator_ConnectServer(locator, name, NULL, NULL, NULL, WBEM_FLAG_CONNECT_USE_MAX_WAIT, NULL, NULL, &services);
    SysFreeString(name);
    if (SUCCEEDED(hr))
        hr = CoSetProxyBlanket((IUnknown *)services, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL, RPC_C_AUTHN_LEVEL_CALL,
                               RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
    inv_line("fact", key, FAILED(hr) ? "error:%08lX" : "ok", hr);
    return FAILED(hr) ? NULL : services;
}

static void wmi_facts(int serial)
{
    /** Classes whose emptiness alone is known to give a virtual machine away. */
    static const wchar_t *const counted[] = {L"Win32_Fan", L"Win32_TemperatureProbe", L"Win32_VoltageProbe", L"Win32_CacheMemory",
                                             L"Win32_PortConnector", L"Win32_MemoryDevice", L"Win32_MemoryArray"};
    IWbemLocator *locator = NULL;
    wmi_end = GetTickCount64() + AllWait;
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr))
        hr = CoInitializeSecurity(NULL, -1, NULL, NULL, RPC_C_AUTHN_LEVEL_DEFAULT, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE, NULL);
    if (SUCCEEDED(hr)) hr = CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER, &IID_IWbemLocator, (void **)&locator);
    if (FAILED(hr)) {
        inv_line("fact", "wmi", "error:%08lX", hr);
        return;
    }
    IWbemServices *s = wmi_connect(locator, L"ROOT\\CIMV2", "wmi");
    if (s) {
        wmi_class(s, L"Win32_ComputerSystem", LIST(L"HypervisorPresent", L"Manufacturer", L"Model", L"SystemFamily", L"TotalPhysicalMemory",
                                                    L"NumberOfProcessors", L"NumberOfLogicalProcessors", L"BootupState", L"ThermalState"));
        wmi_class(s, L"Win32_Processor", LIST(L"VirtualizationFirmwareEnabled", L"SecondLevelAddressTranslationExtensions",
                                               L"VMMonitorModeExtensions", L"Name", L"Manufacturer", L"ProcessorId", L"Revision",
                                               L"MaxClockSpeed", L"ExtClock", L"NumberOfCores", L"NumberOfEnabledCore", L"ThreadCount",
                                               L"L2CacheSize", L"L3CacheSize", L"SocketDesignation"));
        wmi_class(s, L"Win32_BIOS", LIST(L"Manufacturer", L"SMBIOSBIOSVersion", L"Version", L"ReleaseDate", L"SerialNumber"));
        wmi_class(s, L"Win32_BaseBoard", LIST(L"Manufacturer", L"Product", L"SerialNumber"));
        wmi_class(s, L"Win32_SystemEnclosure", LIST(L"Manufacturer", L"ChassisTypes", L"SerialNumber"));
        wmi_class(s, L"Win32_DiskDrive", LIST(L"Model", L"PNPDeviceID", L"Size", L"InterfaceType", L"FirmwareRevision", L"SerialNumber"));
        wmi_class(s, L"Win32_SystemSlot", LIST(L"SlotDesignation", L"CurrentUsage", L"BusNumber", L"DeviceNumber", L"FunctionNumber", L"Status"));
        wmi_class(s, L"Win32_PhysicalMemory", LIST(L"Capacity", L"DeviceLocator", L"Manufacturer", L"PartNumber", L"Speed"));
        wmi_class(s, L"Win32_VideoController", LIST(L"Name", L"PNPDeviceID", L"AdapterRAM"));
        wmi_class(s, L"Win32_NetworkAdapter", LIST(L"Name", L"PNPDeviceID", L"MACAddress"));
        if (serial) wmi_class(s, L"Win32_SerialPort", LIST(L"DeviceID", L"PNPDeviceID", L"MaxBaudRate", L"Status"));
        for (unsigned i = 0; i < _countof(counted); ++i) wmi_class(s, counted[i], NULL);
        IWbemServices_Release(s);
    }
    s = wmi_connect(locator, L"ROOT\\Microsoft\\Windows\\DeviceGuard", "wmi.device-guard");
    if (s) {
        wmi_class(s, L"Win32_DeviceGuard", LIST(L"VirtualizationBasedSecurityStatus", L"AvailableSecurityProperties",
                                                 L"RequiredSecurityProperties", L"SecurityServicesConfigured", L"SecurityServicesRunning"));
        IWbemServices_Release(s);
    }
    s = wmi_connect(locator, L"ROOT\\WMI", "wmi.root-wmi");
    if (s) {
        wmi_class(s, L"MSAcpi_ThermalZoneTemperature", NULL);
        IWbemServices_Release(s);
    }
    IWbemLocator_Release(locator);
    CoUninitialize();
}

/* ---- Serial port ---- */

void inv_com_facts(const wchar_t *name)
{
    wchar_t path[64];
    char key[80];
    COMMPROP properties = {0};
    COMSTAT status = {0};
    DWORD modem = 0, errors = 0;
    inv_at("serial port");
    swprintf(path, _countof(path), L"\\\\.\\%ls", name);
    snprintf(key, sizeof key, "com.%s", inv_utf8(name));
    const HANDLE port = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (port == INVALID_HANDLE_VALUE) {
        inv_line("fact", key, "error:%lu", GetLastError());
        return;
    }
    GetCommProperties(port, &properties);
    GetCommModemStatus(port, &modem);
    ClearCommError(port, &errors, &status);
    inv_line("fact", key, "open:modem:%lX:errors:%lX:type:%lX:baud:%lX:tx-queue:%lu:rx-queue:%lu", modem, errors, properties.dwProvSubType,
             properties.dwMaxBaud, properties.dwCurrentTxQueue, properties.dwCurrentRxQueue);
    CloseHandle(port);
}

void inv_windows_facts(int serial)
{
    inv_at("features of Windows");
    feature_facts();
    information_facts();
    inv_at("tables of the firmware");
    table_facts('ACPI', "ACPI");
    table_facts('RSMB', "RSMB");
    table_facts('FIRM', "FIRM");
    inv_at("variables of the firmware");
    variable_facts();
    inv_at("registry");
    registry_facts();
    inv_at("measured start");
    measured_facts();
    inv_at("events of the start");
    event_facts();
    inv_at("devices");
    device_facts();
    inv_at("volumes");
    volume_facts();
    inv_at("WMI");
    wmi_facts(serial);
}
