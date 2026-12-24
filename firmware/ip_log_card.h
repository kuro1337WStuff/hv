/** @file What an EFI application needs from the machine to use the serial card that
 * ip_log_pci.h describes: configuration reads, and the card's I/O decode switched on. For
 * ip_loader.c and ip_look.c, before anything of the hypervisor runs. */
#ifndef HV_IP_LOG_CARD_H
#define HV_IP_LOG_CARD_H
#include <Uefi.h>
#include <Protocol/PciIo.h>
#include <intrin.h>
#include "ip_log_pci.h"
#pragma intrinsic(_disable)

/** An IpPciRead: a configuration dword of segment 0 through CF8h and CFCh, with no interrupt
 * between the two. With HWCR bit 20, IoCfgGpFault, it raises #GP (PPR 57896 Rev. 3.00, physical
 * p. 203, for Family 1Ah Model 44h B0; PPR 56713 Rev. 3.05, physical p. 201, for Family 19h
 * Model 61h B1; that another model means the same by it is assumed): the caller has looked. */
static uint32_t ip_card_read(void *ctx, uint32_t address)
{
    (void)ctx;
    const uint64_t flags = __readeflags();
    _disable();
    __outdword(0xcf8, 0x80000000u | address);
    const uint32_t value = __indword(0xcfc);
    __writeeflags(flags);
    return value;
}

/** Ask the firmware to switch the card's I/O decode on.
 * @param switched for ip_card_back(): the firmware's interface to the card. Not written unless
 *                 the answer is EFI_SUCCESS.
 * @return EFI_SUCCESS; EFI_NOT_FOUND: the firmware has no such device; or what it answered. */
static EFI_STATUS ip_card_enable(EFI_BOOT_SERVICES *bs, const IpLogPci *card, EFI_PCI_IO_PROTOCOL **switched)
{
    static EFI_GUID guid = EFI_PCI_IO_PROTOCOL_GUID;
    EFI_HANDLE *handles = 0;
    UINTN count = 0;
    EFI_STATUS status = bs->LocateHandleBuffer(ByProtocol, &guid, 0, &count, &handles);
    if (status != EFI_SUCCESS) return status;
    status = EFI_NOT_FOUND;
    for (UINTN i = 0; i < count; ++i) {
        EFI_PCI_IO_PROTOCOL *io = 0;
        UINTN segment = 0, bus = 0, device = 0, function = 0;
        if (bs->HandleProtocol(handles[i], &guid, (void **)&io) != EFI_SUCCESS || !io ||
            io->GetLocation(io, &segment, &bus, &device, &function) != EFI_SUCCESS) continue;
        if (segment || bus != card->bus || device != card->device || function != card->function) continue;
        status = io->Attributes(io, EfiPciIoAttributeOperationEnable, EFI_PCI_IO_ATTRIBUTE_IO, 0);
        if (status == EFI_SUCCESS) *switched = io;
        break;
    }
    bs->FreePool(handles);
    return status;
}
/** Switch it off again (UEFI 2.11 p. 732). The card's port must not be used after that.
 * @param switched of ip_card_enable(), or NULL: it was on before, and stays so. */
static void ip_card_back(EFI_PCI_IO_PROTOCOL *switched)
{
    if (switched) (void)switched->Attributes(switched, EfiPciIoAttributeOperationDisable, EFI_PCI_IO_ATTRIBUTE_IO, 0);
}
#endif
