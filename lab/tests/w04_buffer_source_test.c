/* Host control of the guest's preparation gates; no PE, VM or boot evidence.
 * Use the EDK II x64 headers; callbacks observe arguments, never read SourceBuffer. */
#include <Uefi.h>
#include <Protocol/DevicePath.h>
#include <Protocol/LoadedImage.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

EFI_GUID gEfiDevicePathProtocolGuid = EFI_DEVICE_PATH_PROTOCOL_GUID;
EFI_GUID gEfiLoadedImageProtocolGuid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
static EFI_SYSTEM_TABLE table;
static EFI_SYSTEM_TABLE *gDxeCoreST = &table;
static int parent, device, child;
static EFI_HANDLE gDxeCoreImageHandle = &parent;
#define W04_BUFFER_SOURCE_HOST_TEST 1
#define W04_BUFFER_SOURCE_PATH 1
#include "../w03/BootManager.c.inc"

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); exit(1); } } while (0)

enum fault { Good, InstallError, NoSource, LoadError, NoChild, LoadedError, NoLoaded,
             BadParent, BadTable, NoBase, EmptyImage, NullDevice, WrongDevice,
             PathError, NoPath, OtherPath };
static enum fault inject;
static unsigned calls;
static UINT32 size;
static VOID *installed;
static EFI_LOADED_IMAGE_PROTOCOL image;

static EFI_STATUS EFIAPI install(EFI_HANDLE *out, EFI_GUID *guid, EFI_INTERFACE_TYPE kind, VOID *iface)
{
    CHECK(++calls == 1 && !*out && guid == &gEfiDevicePathProtocolGuid && kind == EFI_NATIVE_INTERFACE);
    /* Independent wire-format oracle, including inclusive, little-endian last address. */
    UINT8 bytes[28] = {1, 3, 24, 0, 0, 0, 0, 0, 0, 0, 0, 1,
                       0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x7f, 0xff, 4, 0};
    UINT64 last = 0x1000000ULL + size - 1;
    memcpy(bytes + 16, &last, sizeof(last));
    CHECK(iface && !memcmp(iface, bytes, sizeof(bytes)));
    installed = iface;
    *out = inject == NoSource ? NULL : &device;
    return inject == InstallError ? EFI_OUT_OF_RESOURCES : EFI_SUCCESS;
}

static EFI_STATUS EFIAPI load(BOOLEAN policy, EFI_HANDLE owner, EFI_DEVICE_PATH_PROTOCOL *path,
                              VOID *buffer, UINTN length, EFI_HANDLE *out)
{
    CHECK(++calls == 2 && !policy && owner == &parent && path == installed);
    CHECK((UINTN)buffer == 0x1000000 && length == size && !*out);
    *out = inject == NoChild ? NULL : &child;
    return inject == LoadError ? EFI_LOAD_ERROR : EFI_SUCCESS;
}

static EFI_STATUS EFIAPI lookup(EFI_HANDLE handle, EFI_GUID *guid, VOID **out)
{
    ++calls;
    if (calls == 3) {
        CHECK(handle == &child && guid == &gEfiLoadedImageProtocolGuid);
        image.ParentHandle = inject == BadParent ? &child : &parent;
        image.SystemTable = inject == BadTable ? NULL : &table;
        image.ImageBase = inject == NoBase ? NULL : &image;
        image.ImageSize = inject == EmptyImage ? 0 : 4096;
        image.DeviceHandle = inject == NullDevice ? NULL : inject == WrongDevice ? &child : &device;
        *out = inject == NoLoaded ? NULL : &image;
        return inject == LoadedError ? EFI_NOT_FOUND : EFI_SUCCESS;
    }
    CHECK(calls == 4 && handle == &device && guid == &gEfiDevicePathProtocolGuid && !*out);
    *out = inject == NoPath ? NULL : inject == OtherPath ? (VOID *)&image : installed;
    return inject == PathError ? EFI_UNSUPPORTED : EFI_SUCCESS;
}

static void run(UINT32 magic, UINT32 length, enum fault fault, BOOLEAN accept, unsigned expected_calls)
{
    W03_FILE_DESCRIPTOR desc = {magic, length};
    W03_HANDOFF handoff = {0};
    inject = fault;
    size = length;
    calls = 0;
    installed = NULL;
    CHECK(W03PrepareBootManager(&desc, &handoff) == accept && calls == expected_calls);
    if (accept) CHECK(handoff.Child == &child && handoff.Source == &device && handoff.Loaded == &image);
}

int main(void)
{
    EFI_BOOT_SERVICES boot = {0};
    const UINT32 magic = 0x33424d57;
    boot.InstallProtocolInterface = install;
    boot.LoadImage = load;
    boot.HandleProtocol = lookup;
    table.BootServices = &boot;
    run(0, 512, Good, FALSE, 0);
    run(magic, 0, Good, FALSE, 0);
    run(magic, 0x1000001, Good, FALSE, 0);
    run(magic, 0xffffffff, Good, FALSE, 0);
    run(magic, 1, Good, TRUE, 4);
    run(magic, 0x12345, Good, TRUE, 4);
    run(magic, 0x1000000, Good, TRUE, 4);
    for (int f = InstallError; f <= OtherPath; ++f) {
        unsigned stop = f <= NoSource ? 1U : f <= NoChild ? 2U : f <= WrongDevice ? 3U : 4U;
        run(magic, 4096, (enum fault)f, FALSE, stop);
    }
    puts("W04 buffer-source host controls passed (no guest execution).");
    return 0;
}
