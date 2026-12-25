/** @file For the bench: the program in front of a loader with HV_IP_LINK. It is BOOTX64.EFI of its medium,
 * starts the loader that is beside it under another name, and must not get control back. It stands for
 * the firmware's boot manager, which would go on in its boot order after a return (UEFI 2.11, physical
 * p. 153).
 *
 * The loader refuses there by itself: BOOTX64.EFI is not its own file, so something else can start a
 * system here, LINK WINDOWS ALONE (ip_shut_start.h).
 *
 * Lines:
 *   HV:IP:STARTER:LOADER            once, in front of the loader's first
 *   HV:IP:STARTER:REFUSE RETURNED=  the loader came back, with this status. That is the failure which the
 *                                   program is for, and what refuse-returns has to show. It is no stop
 *                                   line, because the loader's own refusal is one already
 *   HV:IP:STARTER:STATUS=           in front of the stop STARTER NO LOADER: nothing was tried. Without a UART
 *                                   at 3F8h nobody reads it, but it stays there all the same */
#include <Uefi.h>
#include <Protocol/DevicePath.h>
#include <Protocol/LoadedImage.h>
#include <intrin.h>
#include "ip_log.h"
#pragma intrinsic(_disable)

#define NO_LOADER "HV:IP:STARTER:STATUS="
#define NO_LOADER_STOP "\r\nHV:STOCK:STOP:STARTER NO LOADER"

static IpLog log_;
static void out(const char *text) { ip_log_text(&log_, text); }
/** Say what happened and stay, so that the firmware does not go on in its boot order here either. */
__declspec(noreturn) static void stay(const char *line, EFI_STATUS status, const char *more)
{
    out(line); ip_log_hex(&log_, status); out(more); out("\r\n");
    ip_log_drain(&log_);
    for (;;) { _disable(); __halt(); }
}

EFI_STATUS EFIAPI EfiMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    static EFI_GUID loaded_image = EFI_LOADED_IMAGE_PROTOCOL_GUID, device_path = EFI_DEVICE_PATH_PROTOCOL_GUID;
    static const CHAR16 name[] = L"\\EFI\\BOOT\\HVLOADER.EFI"; /* build.cmd, :inplace_starter */
    static uint8_t path[4096];
    EFI_BOOT_SERVICES *bs = st->BootServices;
    EFI_LOADED_IMAGE_PROTOCOL *own = 0;
    const uint8_t *volume = 0;
    EFI_HANDLE loader = 0;
    if (ip_log_open(&log_, 0x3f8, 1, IpUartPorts)) stay(NO_LOADER, EFI_DEVICE_ERROR, NO_LOADER_STOP);
    EFI_STATUS status = bs->HandleProtocol(image, &loaded_image, (void **)&own);
    if (status == EFI_SUCCESS) status = bs->HandleProtocol(own->DeviceHandle, &device_path, (void **)&volume);
    if (status != EFI_SUCCESS) stay(NO_LOADER, status, NO_LOADER_STOP);

    /* The volume's path, a File Path node with the name (p. 380), and the end. */
    uint32_t used = 0, node = 0;
    for (; volume[used] != 0x7f; used += node) {
        node = volume[used + 2] | (uint32_t)volume[used + 3] << 8;
        if (node < 4 || used + node + 4 + sizeof name + 4 > sizeof path) stay(NO_LOADER, EFI_BAD_BUFFER_SIZE, NO_LOADER_STOP);
    }
    __movsb(path, volume, used);
    path[used] = 4; path[used + 1] = 4; path[used + 2] = (uint8_t)(4 + sizeof name); /* the rest is 0 */
    __movsb(path + used + 4, (const uint8_t *)name, sizeof name);
    used += 4 + (uint32_t)sizeof name;
    path[used] = 0x7f; path[used + 1] = 0xff; path[used + 2] = 4;
    status = bs->LoadImage(FALSE, image, (EFI_DEVICE_PATH_PROTOCOL *)path, 0, 0, &loader);
    if (status != EFI_SUCCESS) stay(NO_LOADER, status, NO_LOADER_STOP);
    out("HV:IP:STARTER:LOADER\r\n");
    ip_log_drain(&log_);
    status = bs->StartImage(loader, 0, 0);
    ip_log_setup(log_.base, log_.divisor); /* the loader has used the port */
    stay("HV:IP:STARTER:REFUSE RETURNED=", status, "");
}
