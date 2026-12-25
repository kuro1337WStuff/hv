/* hvconfig.c - a driver for the test Windows that reads the header, 00h to 3Ch, of every PCI function in
 * both ways, by the ports CF8h and CFCh and by the memory that the MCFG table names, and writes what it
 * found into a file. It writes to no register but CF8h, which it puts back.
 *
 * Usage, as an administrator, in a Windows that loads test-signed drivers:
 *   sc create hvconfig type= kernel binPath= <full path of hvconfig.sys>
 *   sc start hvconfig          always fails: DriverEntry() does all of the work and returns an error, so
 *                              that Windows unloads the driver again. The file says whether it worked
 *   sc delete hvconfig
 * The file is %SystemRoot%\Temp\hvconfig.txt. A run replaces the one before.
 *
 * Lines:
 *   window base= first= last=     one for each entry of segment 0 in MCFG
 *   port <bus:device.function> <16 doublewords>, memory <the same>
 *                                 a function whose doubleword at 00h is not all ones
 *   refused <what> <status>       a way that was not read
 *   hvconfig-v1 result=DONE port= memory=
 *                                 the last line, with the number of functions; FULL instead of DONE if
 *                                 the buffer was too small. Without this line the file is not whole
 *
 * What a place without a function reads is not taken from a manual: the PPR says all ones for functions
 * inside the processor of its one model (p. 41). So a scan says something only beside a scan of the same
 * machine without the hypervisor.
 *
 * "p." is a physical page of the PPR 57896 Rev. 3.00 for Family 1Ah Model 44h; "APM p." one of the AMD
 * APM volumes 1-5 PDF (24593 Rev. 3.46). For other machines what the PPR says is an assumption.
 *
 * Built without the driver kit, so what it takes from the kernel is declared here. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <intrin.h>

#define KERNEL __declspec(dllimport)
KERNEL ULONG_PTR KeIpiGenericCall(ULONG_PTR (*each)(ULONG_PTR), ULONG_PTR context);
KERNEL void *MmMapIoSpaceEx(LARGE_INTEGER at, SIZE_T bytes, ULONG protect);
KERNEL void MmUnmapIoSpace(void *base, SIZE_T bytes);
KERNEL NTSTATUS NTAPI ZwQuerySystemInformation(int what, void *out, ULONG bytes, ULONG *needed);
KERNEL NTSTATUS NTAPI ZwCreateFile(HANDLE *file, ACCESS_MASK access, OBJECT_ATTRIBUTES *name, IO_STATUS_BLOCK *io,
                                   LARGE_INTEGER *size, ULONG attributes, ULONG share, ULONG disposition, ULONG options,
                                   void *ea, ULONG ea_bytes);
KERNEL NTSTATUS NTAPI ZwWriteFile(HANDLE file, HANDLE event, void *apc, void *context, IO_STATUS_BLOCK *io, const void *data,
                                  ULONG bytes, LARGE_INTEGER *offset, ULONG *key);
KERNEL NTSTATUS NTAPI ZwClose(HANDLE file);

unsigned int ip_mmcfg_read(unsigned long long at); /* firmware\ip_pci_access.asm; the contract is there */

enum { Functions = 8, Registers = 16, FirmwareTable = 76, KernelHandle = 0x200, Cancelled = (int)0xC0000120 };

static char text[1 << 18];
static ULONG used, full;
static struct { ULONG provider, action, table, bytes; UCHAR data[4096]; } firmware;

/* One device, all functions. Filled by one of the two ways. */
static ULONG header[Functions][Registers];

/* ---- text ---- */
static void put(const char *s)
{
    for (; *s; ++s) {
        if (used == sizeof text) { full = 1; return; }
        text[used++] = *s;
    }
}
static void put_hex(unsigned long long value, int digits)
{
    char s[17];
    s[digits] = 0;
    while (digits--) { s[digits] = "0123456789abcdef"[value & 15]; value >>= 4; }
    put(s);
}
static ULONG put_device(const char *way, ULONG bus, ULONG device)
{
    ULONG found = 0;
    for (ULONG f = 0; f < Functions; ++f) {
        if (header[f][0] == 0xffffffff) continue;
        ++found;
        put(way); put(" "); put_hex(bus, 2); put(":"); put_hex(device, 2); put("."); put_hex(f, 1);
        for (ULONG r = 0; r < Registers; ++r) { put(" "); put_hex(header[f][r], 8); }
        put("\r\n");
    }
    return found;
}

/* ---- by ports ---- */
static volatile LONG entered, done;

/* The address at CF8h and the data at CFCh are two steps (p. 42), and nobody else may set another address
 * between them. So all processors come here, the first one reads, and the others wait for it with their
 * interrupts held back. That wait ends: the first one makes at most 8 * 16 reads and waits for nobody.
 * An NMI and an SMI are not held back by that (APM pp. 713, 798). If a handler left another address at CF8h,
 * a line here would be wrong, and would differ from that of the same function read by memory. */
static ULONG_PTR read_by_port(ULONG_PTR place)
{
    if (_InterlockedIncrement(&entered) != 1) {
        while (!done) _mm_pause();
        return 0;
    }
    const ULONG before = __indword(0xcf8);
    for (ULONG f = 0; f < Functions; ++f)
        for (ULONG r = 0; r < Registers; ++r) {
            if (r && header[f][0] == 0xffffffff) break;
            __outdword(0xcf8, 0x80000000 | (ULONG)place << 11 | f << 8 | r << 2);
            header[f][r] = __indword(0xcfc);
        }
    __outdword(0xcf8, before);
    _InterlockedExchange(&done, 1);
    return 0;
}
static ULONG scan_ports(void)
{
    ULONG found = 0;
    for (ULONG place = 0; place < 256 * 32; ++place) {
        entered = done = 0; /* nobody is in read_by_port(): the call returns behind the last one */
        KeIpiGenericCall(read_by_port, place);
        found += put_device("port", place >> 5, place & 31);
    }
    return found;
}

/* ---- by memory ---- */
/* The window is mapped uncached, as p. 40 asks for. The type is UC only where the MTRRs say UC as well;
 * with any other type there, page type UC gives CD, which is uncacheable too (APM pp. 661, 694). Which page
 * type Windows takes for PAGE_NOCACHE is not looked up: with UC- an MTRR of type WC would win (p. 694 there).
 * A mapping that Windows has for itself has to be uncached too: one page must not be mapped both cacheable
 * and not (APM p. 695). */
static ULONG scan_window(unsigned long long base, ULONG first, ULONG last)
{
    ULONG found = 0;
    for (ULONG bus = first; bus <= last; ++bus) {
        LARGE_INTEGER at;
        at.QuadPart = (LONGLONG)(base + ((unsigned long long)bus << 20));
        void *const window = MmMapIoSpaceEx(at, 1 << 20, PAGE_READONLY | PAGE_NOCACHE);
        if (!window) { put("refused bus "); put_hex(bus, 2); put(" 0\r\n"); continue; }
        for (ULONG device = 0; device < 32; ++device) {
            for (ULONG f = 0; f < Functions; ++f)
                for (ULONG r = 0; r < Registers; ++r) {
                    if (r && header[f][0] == 0xffffffff) break;
                    header[f][r] = ip_mmcfg_read((ULONG_PTR)window + (device << 15 | f << 12 | r << 2));
                }
            found += put_device("memory", bus, device);
        }
        MmUnmapIoSpace(window, 1 << 20);
    }
    return found;
}
static ULONG scan_memory(void)
{
    ULONG found = 0;
    firmware.provider = 'ACPI';
    firmware.action = 1; /* get */
    firmware.table = 'GFCM'; /* the bytes "MCFG" */
    firmware.bytes = sizeof firmware.data;
    const NTSTATUS status = ZwQuerySystemInformation(FirmwareTable, &firmware, sizeof firmware, 0);
    if (status < 0) { put("refused MCFG "); put_hex((ULONG)status, 8); put("\r\n"); return 0; }
    /* Entries of 16 bytes behind 44: base, segment, first and last bus, as ip_pci_mcfg() reads them. */
    for (ULONG i = 44; i + 16 <= firmware.bytes && i + 16 <= sizeof firmware.data; i += 16) {
        const UCHAR *const entry = firmware.data + i;
        const unsigned long long base = *(const unsigned long long UNALIGNED *)entry;
        if (*(const USHORT UNALIGNED *)(entry + 8)) continue;
        put("window base="); put_hex(base, 16); put(" first="); put_hex(entry[10], 2);
        put(" last="); put_hex(entry[11], 2); put("\r\n");
        found += scan_window(base, entry[10], entry[11]);
    }
    return found;
}

NTSTATUS DriverEntry(void *driver, UNICODE_STRING *registry)
{
    static wchar_t path[] = L"\\SystemRoot\\Temp\\hvconfig.txt";
    UNICODE_STRING name = { sizeof path - sizeof *path, sizeof path, path };
    OBJECT_ATTRIBUTES file_name;
    IO_STATUS_BLOCK io;
    HANDLE file;
    (void)driver; (void)registry;

    const ULONG ports = scan_ports(), memory = scan_memory();
    /* The last line has its own room, so that it is there when the buffer was too small. */
    if (used > sizeof text - 80) { used = sizeof text - 80; full = 1; }
    const char *const result = full ? "\r\nhvconfig-v1 result=FULL port=" : "hvconfig-v1 result=DONE port=";
    put(result); put_hex(ports, 4); put(" memory="); put_hex(memory, 4); put("\r\n");

    InitializeObjectAttributes(&file_name, &name, OBJ_CASE_INSENSITIVE | KernelHandle, 0, 0);
    NTSTATUS status = ZwCreateFile(&file, GENERIC_WRITE | SYNCHRONIZE, &file_name, &io, 0, FILE_ATTRIBUTE_NORMAL, 0,
                                   FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, 0, 0);
    if (status < 0) return status;
    status = ZwWriteFile(file, 0, 0, 0, &io, text, used, 0, 0);
    ZwClose(file);
    return status < 0 ? status : Cancelled;
}
